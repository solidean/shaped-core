#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/string/string.hh>
#include <nexus/test.hh>
#include <shaped-graphics/binding/binding.hh>
#include <shaped-graphics/binding/binding_group.hh> // sg::named_view, sg::slotted_view
#include <shaped-graphics/binding/binding_group_layout.hh>
#include <shaped-graphics/binding/staging_binding_group.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/exceptions.hh>
#include <shaped-graphics/resource/buffer.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/resource/raw_texture.hh>
#include <shaped-graphics/resource/texture.hh>
#include <shaped-graphics/resource/texture_descriptions.hh>

using namespace cc::primitive_defines;

// libs/graphics/shaped-graphics/docs/concepts/bindings.md, "A writable binding that is no array is never null".
// A buffer view of 0 bytes on a writable binding that is no array is refused on every backend.
// An array element may be null even in a writable array, vacant or a view of 0 bytes, and a read-only binding takes both.
// These pin both sides at group creation on both scopes, by name and by slot, and at a staging group's snapshot.
// A write through a null element is undefined, so nothing here dispatches.
// Each test is an INVOCABLE_TEST run against every available backend (see tests/context/context-test.cc).

namespace
{
// The bytes binding every buffer case below is built on.
[[nodiscard]] sg::binding bytes_binding(cc::string_view name, u32 count, sg::access_mode access)
{
    return {.name = cc::string(name),
            .space = 0,
            .index = 0,
            .count = count,
            .type = sg::binding_type::bytes,
            .access = access};
}

[[nodiscard]] sg::binding_group_layout_handle layout_of(sg::context_handle const& ctx, sg::binding const& b)
{
    return ctx->uncached.create_binding_group_layout(cc::span<sg::binding const>(&b, 1));
}

// A buffer of `size` bytes usable both read-only and read-write, so one buffer serves either access.
[[nodiscard]] sg::buffer<byte> make_buffer(sg::context_handle const& ctx, isize size)
{
    return sg::buffer<byte>::from_raw(ctx->persistent.create_raw_buffer(
        size, sg::buffer_usage::readonly_buffer | sg::buffer_usage::readwrite_buffer));
}

// The view of `buf` a binding of `access` takes.
[[nodiscard]] sg::raw_view view_of(sg::buffer<byte> const& buf, sg::access_mode access)
{
    if (access == sg::access_mode::read)
        return buf.as_readonly_buffer();
    return buf.as_readwrite_buffer();
}

// `count` views of `access` over `buf`, with the elements in `vacant` left vacant.
[[nodiscard]] cc::vector<sg::raw_view> elements_of(sg::buffer<byte> const& buf,
                                                   sg::access_mode access,
                                                   int count,
                                                   std::initializer_list<int> vacant)
{
    auto elements = cc::vector<sg::raw_view>();
    for (auto i = 0; i < count; ++i)
        elements.push_back(view_of(buf, access));
    for (auto const i : vacant)
        elements[i] = sg::vacant_view{};
    return elements;
}

// Why `create` threw sg::binding_group_exception, or nullopt when it created a group.
[[nodiscard]] cc::optional<cc::string> refusal_of(auto&& create)
{
    try
    {
        auto const group = create();
        CHECK(group != nullptr);
        return {};
    }
    catch (sg::binding_group_exception const& e)
    {
        return cc::string(e.message());
    }
}

// The four ways to create a group: persistent or transient, by name or by slot.
// Each returns why the group was refused, or nullopt when it was created.
struct creation
{
    cc::string_view what;
    cc::optional<cc::string> (*create)(sg::context_handle const& ctx,
                                       sg::binding_group_layout_handle const& layout,
                                       cc::string const& name,
                                       sg::bound_view const& view);
};

creation const creations[] = {
    {.what = "persistent by name",
     .create =
         [](sg::context_handle const& ctx,
            sg::binding_group_layout_handle const& layout,
            cc::string const& name,
            sg::bound_view const& view)
     {
         auto const nv = sg::named_view{.name = name, .view = view};
         return refusal_of(
             [&] { return ctx->persistent.create_binding_group(layout, cc::span<sg::named_view const>(&nv, 1)); });
     }},
    {.what = "persistent by slot",
     .create =
         [](sg::context_handle const& ctx,
            sg::binding_group_layout_handle const& layout,
            cc::string const&,
            sg::bound_view const& view)
     {
         auto const sv = sg::slotted_view{.slot = sg::binding_slot(0), .view = view};
         return refusal_of(
             [&] { return ctx->persistent.create_binding_group(layout, cc::span<sg::slotted_view const>(&sv, 1)); });
     }},
    {.what = "transient by name",
     .create =
         [](sg::context_handle const& ctx,
            sg::binding_group_layout_handle const& layout,
            cc::string const& name,
            sg::bound_view const& view)
     {
         auto const nv = sg::named_view{.name = name, .view = view};
         return refusal_of(
             [&] { return ctx->transient.create_binding_group(layout, cc::span<sg::named_view const>(&nv, 1)); });
     }},
    {.what = "transient by slot",
     .create =
         [](sg::context_handle const& ctx,
            sg::binding_group_layout_handle const& layout,
            cc::string const&,
            sg::bound_view const& view)
     {
         auto const sv = sg::slotted_view{.slot = sg::binding_slot(0), .view = view};
         return refusal_of(
             [&] { return ctx->transient.create_binding_group(layout, cc::span<sg::slotted_view const>(&sv, 1)); });
     }},
};

// Why `staging` refused to mint a group, or nullopt when it minted one.
[[nodiscard]] cc::optional<cc::string> refusal_of_snapshot(sg::staging_binding_group& staging)
{
    auto const group = staging.try_snapshot();
    if (group.has_error())
        return group.error().to_string();
    CHECK(group.value() != nullptr);
    return {};
}

// A storage image of the portable rgba8_unorm format.
[[nodiscard]] sg::texture_2d make_image(sg::context_handle const& ctx)
{
    auto desc = sg::texture_description();
    desc.format = sg::pixel_format::rgba8_unorm;
    desc.dimension = sg::texture_dimension::d2;
    desc.width = 16;
    desc.height = 16;
    desc.usage = sg::texture_usage::image;
    return sg::texture_2d::from_raw(ctx->persistent.create_raw_texture(desc));
}

[[nodiscard]] sg::binding image_binding(u32 count, sg::access_mode access)
{
    auto b = sg::binding{.name = "Images",
                         .space = 0,
                         .index = 0,
                         .count = count,
                         .type = sg::binding_type::image,
                         .access = access};
    b.texture_dimension = sg::texture_view_dimension::tex_2d;
    b.image_format = sg::pixel_format::rgba8_unorm;
    return b;
}
} // namespace

// --- group creation ---------------------------------------------------------------------------------

INVOCABLE_TEST("sg - a writable binding refuses a view of 0 bytes at creation", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const scalar = bytes_binding("Output", 1, sg::access_mode::read_write);
    auto const layout = layout_of(ctx, scalar);
    REQUIRE(layout != nullptr);

    // An empty buffer, and a view covering no byte of a buffer that has some: both hold 0 bytes.
    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);
    sg::raw_view const nulls[] = {
        sg::raw_view(empty.as_readwrite_buffer()),
        sg::raw_view(full.as_readwrite_buffer(cc::offset_size{.offset = 0, .size = 0})),
    };

    for (auto const& c : creations)
    {
        for (auto const& null : nulls)
        {
            auto const refused = c.create(ctx, layout, "Output", null);
            REQUIRE(refused.has_value()).context(c.what);
            CHECK(refused.value().contains("Output")).context(c.what).dump("message", refused.value());
            CHECK(refused.value().contains("0 bytes")).context(c.what).dump("message", refused.value());
        }
        CHECK(!c.create(ctx, layout, "Output", full.as_readwrite_buffer()).has_value()).context(c.what);
    }
}

INVOCABLE_TEST("sg - a refused writable view of 0 bytes throws binding_group_exception", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const empty = make_buffer(ctx, 0);
    auto const layout = layout_of(ctx, bytes_binding("Output", 1, sg::access_mode::read_write));
    REQUIRE(layout != nullptr);

    auto const nv = sg::named_view{.name = "Output", .view = empty.as_readwrite_buffer()};
    auto const named = cc::span<sg::named_view const>(&nv, 1);
    auto const sv = sg::slotted_view{.slot = sg::binding_slot(0), .view = empty.as_readwrite_buffer()};
    auto const slotted = cc::span<sg::slotted_view const>(&sv, 1);

    CHECK_THROWS_AS(ctx->persistent.create_binding_group(layout, named), sg::binding_group_exception);
    CHECK_THROWS_AS(ctx->persistent.create_binding_group(layout, slotted), sg::binding_group_exception);
    CHECK_THROWS_AS(ctx->transient.create_binding_group(layout, named), sg::binding_group_exception);
    CHECK_THROWS_AS(ctx->transient.create_binding_group(layout, slotted), sg::binding_group_exception);
}

INVOCABLE_TEST("sg - a read-only binding takes a view of 0 bytes at creation", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const b = bytes_binding("Input", 1, sg::access_mode::read);
    auto const layout = layout_of(ctx, b);
    REQUIRE(layout != nullptr);

    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);
    sg::raw_view const nulls[] = {
        sg::raw_view(empty.as_readonly_buffer()),
        sg::raw_view(full.as_readonly_buffer(cc::offset_size{.offset = 0, .size = 0})),
    };

    for (auto const& c : creations)
        for (auto const& null : nulls)
        {
            auto const refused = c.create(ctx, layout, "Input", null);
            CHECK(!refused.has_value()).context(c.what).dump("message", refused.value_or(cc::string()));
        }
}

INVOCABLE_TEST("sg - a writable buffer array takes vacant elements at creation", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const buf = make_buffer(ctx, 256);
    auto const b = bytes_binding("Outputs", 6, sg::access_mode::read_write);
    auto const layout = layout_of(ctx, b);
    REQUIRE(layout != nullptr);

    for (auto const& c : creations)
    {
        auto const partly = c.create(ctx, layout, "Outputs", elements_of(buf, b.access, 6, {1, 5}));
        CHECK(!partly.has_value()).context(c.what).dump("message", partly.value_or(cc::string()));
        auto const wholly = c.create(ctx, layout, "Outputs", elements_of(buf, b.access, 6, {0, 1, 2, 3, 4, 5}));
        CHECK(!wholly.has_value()).context(c.what).dump("message", wholly.value_or(cc::string()));
        auto const filled = c.create(ctx, layout, "Outputs", elements_of(buf, b.access, 6, {}));
        CHECK(!filled.has_value()).context(c.what).dump("message", filled.value_or(cc::string()));
    }
}

INVOCABLE_TEST("sg - a writable buffer array takes elements of 0 bytes at creation", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);
    auto const b = bytes_binding("Outputs", 4, sg::access_mode::read_write);
    auto const layout = layout_of(ctx, b);
    REQUIRE(layout != nullptr);

    // Both kinds of 0 bytes beside a vacant element and a real view.
    auto mixed = elements_of(full, b.access, 4, {2});
    mixed[1] = full.as_readwrite_buffer(cc::offset_size{.offset = 0, .size = 0});
    mixed[3] = empty.as_readwrite_buffer();

    for (auto const& c : creations)
    {
        auto const partly = c.create(ctx, layout, "Outputs", mixed);
        CHECK(!partly.has_value()).context(c.what).dump("message", partly.value_or(cc::string()));
        auto const wholly = c.create(ctx, layout, "Outputs", elements_of(empty, b.access, 4, {}));
        CHECK(!wholly.has_value()).context(c.what).dump("message", wholly.value_or(cc::string()));
    }
}

INVOCABLE_TEST("sg - a read-only buffer array takes vacant elements at creation", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const buf = make_buffer(ctx, 256);
    auto const b = bytes_binding("Inputs", 6, sg::access_mode::read);
    auto const layout = layout_of(ctx, b);
    REQUIRE(layout != nullptr);

    for (auto const& c : creations)
    {
        auto const partly = c.create(ctx, layout, "Inputs", elements_of(buf, b.access, 6, {1, 5}));
        CHECK(!partly.has_value()).context(c.what).dump("message", partly.value_or(cc::string()));
        auto const wholly = c.create(ctx, layout, "Inputs", elements_of(buf, b.access, 6, {0, 1, 2, 3, 4, 5}));
        CHECK(!wholly.has_value()).context(c.what).dump("message", wholly.value_or(cc::string()));
    }
}

INVOCABLE_TEST("sg - a writable image array takes vacant elements at creation", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const write = image_binding(3, sg::access_mode::write);
    auto const layout = ctx->uncached.try_create_binding_group_layout(cc::span<sg::binding const>(&write, 1));
    if (!layout.has_value())
        SKIP("this device builds no writable image array");

    auto const image = make_image(ctx);
    auto partly = cc::vector<sg::raw_view>();
    partly.push_back(image.as_image_view<sg::pixel_format::rgba8_unorm>());
    partly.push_back(sg::vacant_view{});
    partly.push_back(image.as_image_view<sg::pixel_format::rgba8_unorm>());
    auto wholly = cc::vector<sg::raw_view>();
    for (auto i = 0; i < 3; ++i)
        wholly.push_back(sg::vacant_view{});

    for (auto const& c : creations)
        for (auto const& elements : {partly, wholly})
        {
            auto const refused = c.create(ctx, layout.value(), "Images", elements);
            CHECK(!refused.has_value()).context(c.what).dump("message", refused.value_or(cc::string()));
        }

    // The same array read only takes the vacancy too.
    auto const read = image_binding(3, sg::access_mode::read);
    auto const read_layout = ctx->uncached.try_create_binding_group_layout(cc::span<sg::binding const>(&read, 1));
    if (!read_layout.has_value())
        return;
    for (auto const& c : creations)
    {
        auto const refused = c.create(ctx, read_layout.value(), "Images", partly);
        CHECK(!refused.has_value()).context(c.what).dump("message", refused.value_or(cc::string()));
    }
}

// --- staging_binding_group ------------------------------------------------------------------------

INVOCABLE_TEST("sg - a staging writable binding refuses a view of 0 bytes until set again",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);

    auto staging = ctx->persistent.create_staging_binding_group(
        layout_of(ctx, bytes_binding("Output", 1, sg::access_mode::read_write)));
    REQUIRE(staging != nullptr);
    staging->set_binding("Output", empty.as_readwrite_buffer());
    auto const refused = refusal_of_snapshot(*staging);
    REQUIRE(refused.has_value());
    CHECK(refused.value().contains("Output")).dump("message", refused.value());
    CHECK(refused.value().contains("0 bytes")).dump("message", refused.value());
    CHECK_THROWS_AS(staging->snapshot(), sg::binding_group_exception);
    // Refused again, not forgotten after one report.
    CHECK(refusal_of_snapshot(*staging).has_value());

    // Another null does not lift it, a real view does.
    staging->set_binding("Output", full.as_readwrite_buffer(cc::offset_size{.offset = 0, .size = 0}));
    CHECK(refusal_of_snapshot(*staging).has_value());
    staging->set_binding("Output", full.as_readwrite_buffer());
    auto const lifted = refusal_of_snapshot(*staging);
    CHECK(!lifted.has_value()).dump("message", lifted.value_or(cc::string()));
}

INVOCABLE_TEST("sg - a staging read-only binding takes a view of 0 bytes", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const empty = make_buffer(ctx, 0);
    auto staging
        = ctx->persistent.create_staging_binding_group(layout_of(ctx, bytes_binding("Input", 1, sg::access_mode::read)));
    REQUIRE(staging != nullptr);
    staging->set_binding("Input", empty.as_readonly_buffer());
    auto const taken = staging->try_snapshot();
    CHECK(taken.has_value()).dump("message", taken.has_error() ? taken.error().to_string() : cc::string());
}

INVOCABLE_TEST("sg - a staging writable array snapshots with vacant elements", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const buf = make_buffer(ctx, 256);
    auto const view = buf.as_readwrite_buffer();
    auto staging = ctx->persistent.create_staging_binding_group(
        layout_of(ctx, bytes_binding("Outputs", 5, sg::access_mode::read_write)));
    REQUIRE(staging != nullptr);
    auto const slot = staging->slot_of("Outputs");

    // Never filled, only declared deliberately empty.
    staging->unset_array(slot);
    auto const untouched = refusal_of_snapshot(*staging);
    CHECK(!untouched.has_value()).dump("message", untouched.value_or(cc::string()));

    staging->set_array_element(slot, 0, view);
    staging->set_array_element(slot, 2, view);
    auto const partly = refusal_of_snapshot(*staging);
    CHECK(!partly.has_value()).dump("message", partly.value_or(cc::string()));

    sg::raw_view const all[] = {view, view, view, view, view};
    staging->set_array(slot, all);
    auto const filled = staging->try_snapshot();
    REQUIRE(filled.has_value());

    // An element unset is a change, so the snapshot is a new group rather than the cached one.
    staging->unset_array_element(slot, 3);
    auto const unset = staging->try_snapshot();
    REQUIRE(unset.has_value());
    CHECK(unset.value() != filled.value());

    staging->unset_array(slot);
    auto const wholly = staging->try_snapshot();
    REQUIRE(wholly.has_value());
    CHECK(wholly.value() != unset.value());
}

INVOCABLE_TEST("sg - a staging writable array snapshots with the elements its ranges clear",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const buf = make_buffer(ctx, 256);
    auto const view = buf.as_readwrite_buffer();
    auto staging = ctx->persistent.create_staging_binding_group(
        layout_of(ctx, bytes_binding("Outputs", 4, sg::access_mode::read_write)));
    REQUIRE(staging != nullptr);
    auto const slot = staging->slot_of("Outputs");

    sg::raw_view const all[] = {view, view, view, view};
    staging->set_array(slot, all);
    auto const filled = staging->try_snapshot();
    REQUIRE(filled.has_value());

    // A replacement clears what its run does not cover: the head before it and the tail after it.
    sg::raw_view const middle[] = {view, view};
    staging->set_array(slot, 1, middle);
    auto const replaced = staging->try_snapshot();
    REQUIRE(replaced.has_value());
    CHECK(replaced.value() != filled.value());

    staging->set_array(slot, all);
    staging->unset_array_range(slot, 1, 2);
    auto const range = staging->try_snapshot();
    REQUIRE(range.has_value());
    CHECK(range.value() != replaced.value());
}

INVOCABLE_TEST("sg - a staging writable array snapshots with elements of 0 bytes", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);
    auto const no_bytes = full.as_readwrite_buffer(cc::offset_size{.offset = 0, .size = 0});
    auto staging = ctx->persistent.create_staging_binding_group(
        layout_of(ctx, bytes_binding("Outputs", 3, sg::access_mode::read_write)));
    REQUIRE(staging != nullptr);
    auto const slot = staging->slot_of("Outputs");

    // By element, beside a real view and a vacant element.
    staging->set_array_element(slot, 0, full.as_readwrite_buffer());
    staging->set_array_element(slot, 1, empty.as_readwrite_buffer());
    auto const element = refusal_of_snapshot(*staging);
    CHECK(!element.has_value()).dump("message", element.value_or(cc::string()));

    sg::raw_view const patch[] = {no_bytes, empty.as_readwrite_buffer()};
    staging->set_array_range(slot, 1, patch);
    auto const range = refusal_of_snapshot(*staging);
    CHECK(!range.has_value()).dump("message", range.value_or(cc::string()));

    sg::raw_view const all[] = {empty.as_readwrite_buffer(), no_bytes, empty.as_readwrite_buffer()};
    staging->set_array(slot, all);
    auto const wholly = refusal_of_snapshot(*staging);
    CHECK(!wholly.has_value()).dump("message", wholly.value_or(cc::string()));
}

INVOCABLE_TEST("sg - a staging read-only array snapshots with vacant elements", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const buf = make_buffer(ctx, 256);
    auto staging
        = ctx->persistent.create_staging_binding_group(layout_of(ctx, bytes_binding("Inputs", 5, sg::access_mode::read)));
    REQUIRE(staging != nullptr);
    auto const slot = staging->slot_of("Inputs");

    staging->set_array_element(slot, 2, buf.as_readonly_buffer());
    auto const partly = staging->try_snapshot();
    CHECK(partly.has_value()).dump("message", partly.has_error() ? partly.error().to_string() : cc::string());

    staging->unset_array(slot);
    auto const wholly = staging->try_snapshot();
    CHECK(wholly.has_value()).dump("message", wholly.has_error() ? wholly.error().to_string() : cc::string());
}

INVOCABLE_TEST("sg - a staging writable image array snapshots with vacant elements", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const write = image_binding(3, sg::access_mode::write);
    auto const layout = ctx->uncached.try_create_binding_group_layout(cc::span<sg::binding const>(&write, 1));
    if (!layout.has_value())
        SKIP("this device builds no writable image array");

    auto staging = ctx->persistent.create_staging_binding_group(layout.value());
    REQUIRE(staging != nullptr);
    auto const slot = staging->slot_of("Images");
    auto const image = make_image(ctx);
    staging->set_array_element(slot, 0, image.as_image_view<sg::pixel_format::rgba8_unorm>());
    staging->set_array_element(slot, 2, image.as_image_view<sg::pixel_format::rgba8_unorm>());
    auto const partly = refusal_of_snapshot(*staging);
    CHECK(!partly.has_value()).dump("message", partly.value_or(cc::string()));

    staging->unset_array(slot);
    auto const wholly = refusal_of_snapshot(*staging);
    CHECK(!wholly.has_value()).dump("message", wholly.value_or(cc::string()));
}

// --- edge cases -------------------------------------------------------------------------------------

INVOCABLE_TEST("sg - a structured writable binding refuses a view of 0 elements, at creation and in staging",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);

    auto const b = sg::binding{.name = "Values",
                               .space = 0,
                               .index = 0,
                               .count = 1,
                               .type = sg::binding_type::buffer,
                               .access = sg::access_mode::read_write};
    auto const layout = layout_of(ctx, b);
    REQUIRE(layout != nullptr);

    auto const usage = sg::buffer_usage::readonly_buffer | sg::buffer_usage::readwrite_buffer;
    auto const full = sg::buffer<u32>::from_raw(ctx->persistent.create_raw_buffer(512, usage));
    auto const empty = sg::buffer<u32>::from_raw(ctx->persistent.create_raw_buffer(0, usage));
    sg::raw_view const nulls[] = {
        sg::raw_view(empty.as_readwrite_buffer()),
        sg::raw_view(full.as_readwrite_buffer(cc::offset_size{.offset = 0, .size = 0})),
        // past its start, at the storage offset alignment, still 0 elements
        sg::raw_view(full.as_readwrite_buffer(cc::offset_size{.offset = 64, .size = 0})),
    };

    for (auto const& c : creations)
    {
        for (auto const& null : nulls)
        {
            auto const refused = c.create(ctx, layout, "Values", null);
            REQUIRE(refused.has_value()).context(c.what);
            CHECK(refused.value().contains("0 bytes")).context(c.what).dump("message", refused.value());
        }
        CHECK(!c.create(ctx, layout, "Values", full.as_readwrite_buffer()).has_value()).context(c.what);
    }

    auto staging = ctx->persistent.create_staging_binding_group(layout);
    REQUIRE(staging != nullptr);
    for (auto const& null : nulls)
    {
        // Held first, so the refusal is the null's and not the binding's first vacancy.
        staging->set_binding("Values", full.as_readwrite_buffer());
        REQUIRE(staging->try_snapshot().has_value());
        staging->set_binding("Values", null);
        auto const refused = staging->try_snapshot();
        REQUIRE(refused.has_error());
        CHECK(refused.error().to_string().contains("0 bytes")).dump("message", refused.error().to_string());
    }
    staging->set_binding("Values", full.as_readwrite_buffer());
    CHECK(staging->try_snapshot().has_value());
}

INVOCABLE_TEST("sg - a structured writable array takes elements of 0 elements, at creation and in staging",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const b = sg::binding{.name = "Values",
                               .space = 0,
                               .index = 0,
                               .count = 3,
                               .type = sg::binding_type::buffer,
                               .access = sg::access_mode::read_write};
    auto const layout = layout_of(ctx, b);
    REQUIRE(layout != nullptr);

    auto const usage = sg::buffer_usage::readonly_buffer | sg::buffer_usage::readwrite_buffer;
    auto const full = sg::buffer<u32>::from_raw(ctx->persistent.create_raw_buffer(512, usage));
    auto const empty = sg::buffer<u32>::from_raw(ctx->persistent.create_raw_buffer(0, usage));
    auto elements = cc::vector<sg::raw_view>();
    elements.push_back(full.as_readwrite_buffer());
    elements.push_back(empty.as_readwrite_buffer());
    elements.push_back(full.as_readwrite_buffer(cc::offset_size{.offset = 64, .size = 0}));

    for (auto const& c : creations)
    {
        auto const refused = c.create(ctx, layout, "Values", elements);
        CHECK(!refused.has_value()).context(c.what).dump("message", refused.value_or(cc::string()));
    }

    auto staging = ctx->persistent.create_staging_binding_group(layout);
    REQUIRE(staging != nullptr);
    staging->set_array(staging->slot_of("Values"), elements);
    auto const refused = refusal_of_snapshot(*staging);
    CHECK(!refused.has_value()).dump("message", refused.value_or(cc::string()));
}

INVOCABLE_TEST("sg - a null in a writable array does not excuse one in the writable binding beside it",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no binding arrays");

    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);
    auto bindings = cc::vector<sg::binding>();
    bindings.push_back(bytes_binding("Inputs", 4, sg::access_mode::read));
    bindings.push_back(bytes_binding("Many", 2, sg::access_mode::read_write));
    bindings.back().index = 4;
    bindings.push_back(bytes_binding("Single", 1, sg::access_mode::read_write));
    bindings.back().index = 6;
    auto const layout = ctx->uncached.create_binding_group_layout(bindings);
    REQUIRE(layout != nullptr);

    auto many = elements_of(full, sg::access_mode::read_write, 2, {0});
    many[1] = empty.as_readwrite_buffer();
    auto views = cc::vector<sg::named_view>();
    views.push_back({.name = "Inputs", .view = elements_of(full, sg::access_mode::read, 4, {0, 1, 2, 3})});
    views.push_back({.name = "Many", .view = many});
    views.push_back({.name = "Single", .view = empty.as_readwrite_buffer()});
    auto const refused = refusal_of([&] { return ctx->persistent.create_binding_group(layout, views); });
    REQUIRE(refused.has_value());
    CHECK(refused.value().contains("Single")).dump("message", refused.value());
    CHECK(!refused.value().contains("Many")).dump("message", refused.value());

    views.back().view = full.as_readwrite_buffer();
    auto const taken = refusal_of([&] { return ctx->persistent.create_binding_group(layout, views); });
    CHECK(!taken.has_value()).dump("message", taken.value_or(cc::string()));

    auto staging = ctx->persistent.create_staging_binding_group(layout);
    REQUIRE(staging != nullptr);
    staging->unset_array("Inputs");
    staging->set_array_element(staging->slot_of("Many"), 1, empty.as_readwrite_buffer());
    staging->set_binding("Single", empty.as_readwrite_buffer());
    auto const staging_refused = refusal_of_snapshot(*staging);
    REQUIRE(staging_refused.has_value());
    CHECK(staging_refused.value().contains("Single")).dump("message", staging_refused.value());
    CHECK(!staging_refused.value().contains("Many")).dump("message", staging_refused.value());

    staging->set_binding("Single", full.as_readwrite_buffer());
    auto const staging_taken = refusal_of_snapshot(*staging);
    CHECK(!staging_taken.has_value()).dump("message", staging_taken.value_or(cc::string()));
}

INVOCABLE_TEST("sg - an unbounded writable array takes null elements, at creation and in staging",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!ctx->supports(sg::feature::unbounded_binding_arrays))
        SKIP("this backend has no unbounded binding arrays");

    auto const empty = make_buffer(ctx, 0);
    auto const full = make_buffer(ctx, 256);
    auto const b = bytes_binding("Outputs", 0, sg::access_mode::read_write);
    auto const layout = ctx->uncached.try_create_binding_group_layout(cc::span<sg::binding const>(&b, 1));
    if (!layout.has_value())
        SKIP("this device builds no unbounded writable array");

    auto mixed = elements_of(full, b.access, 3, {1});
    mixed[2] = empty.as_readwrite_buffer();
    // An unbounded array of one element is still an array, so its only element may be null.
    auto const one = elements_of(empty, b.access, 1, {});
    auto const one_vacant = elements_of(full, b.access, 1, {0});
    for (auto const& c : creations)
        for (auto const& elements : {mixed, one, one_vacant})
        {
            auto const refused = c.create(ctx, layout.value(), "Outputs", elements);
            CHECK(!refused.has_value()).context(c.what).dump("message", refused.value_or(cc::string()));
        }

    // The staging array holds its capacity of elements, the last one vacant here.
    auto staging = ctx->persistent.create_staging_binding_group(layout.value(), 3);
    REQUIRE(staging != nullptr);
    auto const slot = staging->slot_of("Outputs");
    staging->set_array_element(slot, 0, full.as_readwrite_buffer());
    staging->set_array_element(slot, 1, empty.as_readwrite_buffer());
    auto const partly = refusal_of_snapshot(*staging);
    CHECK(!partly.has_value()).dump("message", partly.value_or(cc::string()));

    staging->unset_array(slot);
    auto const wholly = refusal_of_snapshot(*staging);
    CHECK(!wholly.has_value()).dump("message", wholly.value_or(cc::string()));
}

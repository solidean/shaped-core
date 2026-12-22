#include "../shaders/shader_fixtures.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <sg_test_sgl_shaders.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/compute/compute_pipeline.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-shader-library/gpu_affine3.hh>
#include <typed-geometry/linalg/vec.hh>

using namespace cc::primitive_defines;

namespace shaders = sg::test::sgl_shaders;

namespace
{
/// A distinct map per seed, with no symmetric part and every translation lane in use, so a row read as a column or
/// one row moved shows in the result.
slib::gpu_affine3 map_of(f32 k)
{
    return {tg::vec4f(1, k, 0, 2), tg::vec4f(0, 1, 2 * k, -1), tg::vec4f(k, 3, 1, 4)};
}

/// A position mapped by `a`, row by row, as CHK-408 states an affine3 does.
tg::vec3f apply(slib::gpu_affine3 const& a, tg::vec3f p)
{
    auto result = tg::vec3f();
    for (auto r = 0; r < 3; ++r)
        result[r] = a.rows[r][0] * p[0] + a.rows[r][1] * p[1] + a.rows[r][2] * p[2] + a.rows[r][3];
    return result;
}

/// The map whose twelve scalars count up from `first`, row by row: `affine_packed.sgl`'s `numbered`.
slib::gpu_affine3 numbered(f32 first)
{
    auto const row = [&](f32 at) { return tg::vec4f(at, at + 1, at + 2, at + 3); };
    return {row(first), row(first + 4), row(first + 8)};
}

/// The floats of `elements` as memory holds them, back to back.
template <class T>
cc::span<f32 const> scalars_of(cc::span<T const> elements)
{
    static_assert(sizeof(T) % sizeof(f32) == 0 && alignof(T) == alignof(f32));
    return cc::span<f32 const>(reinterpret_cast<f32 const*>(elements.data()),
                               elements.size() * isize(sizeof(T) / sizeof(f32)));
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL affine3 in GPU memory is its three rows, in a block, a buffer, a struct and a packed "
                     "one (CHK-518)",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await shaders::affine_memory::place.acquire_pipeline(*ctx);
    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::affine_memory::placing>();

    constexpr auto k_count = 4;
    auto xfs = cc::vector<slib::gpu_affine3>();
    auto items = cc::vector<shaders::affine_memory::placed>::create_defaulted(k_count);
    auto packed_items = cc::vector<shaders::affine_memory::packed_placed>::create_defaulted(k_count);
    for (auto i = 0; i < k_count; ++i)
    {
        xfs.push_back(map_of(f32(i + 2)));
        items[i].tag = f32(10 * i);
        items[i].xf = map_of(f32(-i - 1));
        packed_items[i].xf = map_of(f32(i + 1) * 0.5f);
        packed_items[i].tag = f32(100 * i);
    }
    auto const camera = map_of(0.5f);

    auto const usage = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src;
    auto const xf_buffer = ctx->persistent.create_buffer_from_data(xfs, sg::buffer_usage::readonly_buffer);
    auto const item_buffer = ctx->persistent.create_buffer_from_data(items, sg::buffer_usage::readonly_buffer);
    auto const packed_buffer = ctx->persistent.create_buffer_from_data(packed_items, sg::buffer_usage::readonly_buffer);
    auto const points = ctx->persistent.create_buffer<tg::vec4f>(k_count, usage);
    auto const written = ctx->persistent.create_buffer<slib::gpu_affine3>(k_count, usage);
    auto const packed_written = ctx->persistent.create_buffer<shaders::affine_memory::packed_placed>(k_count, usage);

    auto cmd = ctx->create_command_list();
    auto const group = ctx->transient.create_binding_group(*cmd, layout,
                                                           shaders::affine_memory::placing{
                                                               .lead = 0.25f,
                                                               .camera = camera,
                                                               .xfs = xf_buffer.as_readonly_buffer(),
                                                               .items = item_buffer.as_readonly_buffer(),
                                                               .packed_items = packed_buffer.as_readonly_buffer(),
                                                               .points = points.as_readwrite_buffer(),
                                                               .written = written.as_readwrite_buffer(),
                                                               .packed_written = packed_written.as_readwrite_buffer(),
                                                           });
    cmd->compute.bind_pipeline(*pipeline);
    cmd->compute.bind_group(0, *group);
    cmd->compute.dispatch_threads(k_count);
    auto const points_back = cmd->download.data_from_buffer(points);
    auto const written_back = cmd->download.data_from_buffer(written);
    auto const packed_back = cmd->download.data_from_buffer(packed_written);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_points = co_await points_back.data();
    auto const got_written = co_await written_back.data();
    auto const got_packed = co_await packed_back.data();
    REQUIRE(got_points.size() == k_count);
    REQUIRE(got_written.size() == k_count);
    REQUIRE(got_packed.size() == k_count);
    for (auto i = 0; i < k_count; ++i)
    {
        // every value is a small integer or a quarter, so the GPU's products are exact
        // the packed map first: DXC without `-Zpr` read a packed affine3 left bare as four columns (EMIT-43)
        auto const p = apply(camera, apply(xfs[i], apply(items[i].xf, apply(packed_items[i].xf, tg::vec3f(1, 2, 3)))));
        auto const tag = items[i].tag + packed_items[i].tag + 0.25f;
        CHECK((got_points[i] == tg::vec4f(p[0], p[1], p[2], tag))).context(cc::format("item {}", i));
        CHECK((got_written[i].rows[0] == xfs[i].rows[2])).context(cc::format("item {}", i));
        CHECK((got_written[i].rows[1] == items[i].xf.rows[0])).context(cc::format("item {}", i));
        CHECK((got_written[i].rows[2] == camera.rows[1])).context(cc::format("item {}", i));
        for (auto r = 0; r < 3; ++r)
            CHECK((got_packed[i].xf.rows[r] == xfs[i].rows[r])).context(cc::format("item {}, packed row {}", i, r));
        CHECK(got_packed[i].tag == 0.25f).context(cc::format("item {}", i));
    }
}

ASYNC_INVOCABLE_TEST("sg - an SGL affine3 a packed layout holds apart is written and read as its three rows (EMIT-259)",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    namespace packed = shaders::affine_packed;
    static_assert(offsetof(packed::offset_placed, xf) == 4 && sizeof(packed::offset_placed) == 64);
    static_assert(offsetof(packed::stacked, xfs) == 4 && sizeof(packed::stacked) == 100);
    static_assert(offsetof(packed::nested_placed, inner) == 8 && sizeof(packed::nested_placed) == 72);

    auto const pack = co_await packed::pack.acquire_pipeline(*ctx);
    auto const unpack = co_await packed::unpack.acquire_pipeline(*ctx);
    auto const pack_layout = ctx->cached.acquire_binding_group_layout<packed::packing>();
    auto const unpack_layout = ctx->cached.acquire_binding_group_layout<packed::unpacking>();

    constexpr auto k_count = 3;
    constexpr auto k_points = 5;
    auto const usage
        = sg::buffer_usage::readwrite_buffer | sg::buffer_usage::readonly_buffer | sg::buffer_usage::copy_src;
    auto const placed = ctx->persistent.create_buffer<packed::offset_placed>(k_count, usage);
    auto const stacks = ctx->persistent.create_buffer<packed::stacked>(k_count, usage);
    auto const nested = ctx->persistent.create_buffer<packed::nested_placed>(k_count, usage);
    auto const points = ctx->persistent.create_buffer<tg::vec4f>(k_count * k_points, usage);
    auto const camera = numbered(1000);

    auto cmd = ctx->create_command_list();
    auto const pack_group = ctx->transient.create_binding_group(*cmd, pack_layout,
                                                                packed::packing{
                                                                    .placed_out = placed.as_readwrite_buffer(),
                                                                    .stacked_out = stacks.as_readwrite_buffer(),
                                                                    .nested_out = nested.as_readwrite_buffer(),
                                                                });
    cmd->compute.bind_pipeline(*pack);
    cmd->compute.bind_group(0, *pack_group);
    cmd->compute.dispatch_threads(k_count);
    auto const unpack_group = ctx->transient.create_binding_group(*cmd, unpack_layout,
                                                                  packed::unpacking{
                                                                      .lead = 0.25f,
                                                                      .camera = camera,
                                                                      .placed_in = placed.as_readonly_buffer(),
                                                                      .stacked_in = stacks.as_readonly_buffer(),
                                                                      .nested_in = nested.as_readonly_buffer(),
                                                                      .points = points.as_readwrite_buffer(),
                                                                  });
    cmd->compute.bind_pipeline(*unpack);
    cmd->compute.bind_group(0, *unpack_group);
    cmd->compute.dispatch_threads(k_count);
    auto const placed_back = cmd->download.data_from_buffer(placed);
    auto const stacks_back = cmd->download.data_from_buffer(stacks);
    auto const nested_back = cmd->download.data_from_buffer(nested);
    auto const points_back = cmd->download.data_from_buffer(points);
    ctx->submit_command_list(cc::move(cmd));

    auto const got_placed = co_await placed_back.data();
    auto const got_stacks = co_await stacks_back.data();
    auto const got_nested = co_await nested_back.data();
    auto const got_points = co_await points_back.data();
    REQUIRE(got_placed.size() == k_count);
    REQUIRE(got_stacks.size() == k_count);
    REQUIRE(got_nested.size() == k_count);
    REQUIRE(got_points.size() == k_count * k_points);

    // as raw scalars every element counts up from its first one, whichever struct it is
    auto const counts_up = [&](cc::string_view name, cc::span<f32 const> scalars, f32 start)
    {
        auto const per_element = scalars.size() / k_count;
        for (auto i = isize(0); i < scalars.size(); ++i)
            CHECK(scalars[i] == start + 100 * f32(i / per_element) + f32(i % per_element))
                .context(cc::format("{} element {} scalar {}", name, i / per_element, i % per_element));
    };
    counts_up("placed", scalars_of<packed::offset_placed>(got_placed), 0);
    counts_up("stacked", scalars_of<packed::stacked>(got_stacks), 0);
    counts_up("nested", scalars_of<packed::nested_placed>(got_nested), -2);

    // and as maps each moves a point as its rows say; every value is a small integer, so the products are exact
    auto const moved = [&](slib::gpu_affine3 const& a, f32 w)
    {
        auto const p = apply(a, tg::vec3f(1, 2, 3));
        return tg::vec4f(p[0], p[1], p[2], w);
    };
    for (auto i = 0; i < k_count; ++i)
    {
        auto const first = 100 * f32(i);
        auto const lower = numbered(first + 1);
        auto const upper = numbered(first + 13);
        auto const is_odd = i % 2 == 1;
        tg::vec4f const expected[] = {
            moved(lower, first + 15),
            moved(is_odd ? upper : lower, first),
            moved(is_odd ? lower : upper, first),
            moved(lower, first - 1),
            moved(camera, 0.25f),
        };
        for (auto k = 0; k < k_points; ++k)
            CHECK((got_points[k_points * i + k] == expected[k])).context(cc::format("element {} point {}", i, k));
    }
}

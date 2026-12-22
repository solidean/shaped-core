#include <clean-core/container/span.hh>
#include <clean-core/memory/shared_ptr.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/atomic.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/binding/binding_group.hh>
#include <shaped-graphics/binding/staging_binding_group.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/raytracing.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/memory/memory_heap.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>
#include <shaped-graphics/raytracing/raytracing_shader_table.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/types.hh>

using namespace cc::primitive_defines;

// Backend-agnostic ray-tracing acceleration-structure builds over the public sg API, run against every available backend.
// These pin the build contract: a BLAS or TLAS builds without device loss, the returned handles are valid and persistent across epochs, and the input validation asserts fire.
// They also pin what builds and binding groups record for the dispatch_rays hit-record check.
// Tracing is tests/pipeline/'s, end to end on every backend with ray tracing.
//
// Ray tracing is a device capability, so each test skips when cmd.raytracing.is_supported() is false — a backend without RT, or an adapter that lacks DXR.

namespace
{
// True if this context's backend supports ray-tracing builds (opens + drops a throwaway list to ask).
bool raytracing_supported(sg::context_handle const& ctx)
{
    auto cmd = ctx->create_command_list();
    bool const supported = cmd->raytracing.is_supported();
    ctx->drop_command_list(cc::move(cmd));
    return supported;
}

// A build-input vertex buffer with one triangle (3 float3 positions), filled through ctx.upload.
sg::raw_buffer_handle make_triangle_vertices(sg::context_handle const& ctx)
{
    float const verts[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    return ctx->persistent.create_buffer_from_data(verts, sg::buffer_usage::accel_structure_build_input).raw();
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - builds a triangle blas and a tlas", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    auto const verts = make_triangle_vertices(ctx);

    sg::blas_triangles tri;
    tri.vertices = verts;
    tri.vertex_count = 3;

    // Build the BLAS then, in the SAME list, a TLAS referencing it.
    // That exercises the intra-list accel_write -> accel_read ordering between the two builds.
    auto const before = ctx->metrics.stats();
    auto cmd = ctx->create_command_list();
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1));
    REQUIRE(blas != nullptr);

    sg::tlas_instance inst;
    inst.blas = blas;
    inst.instance_id = 7;
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&inst, 1));
    REQUIRE(tlas != nullptr);
    ctx->submit_command_list(cc::move(cmd));

    // Each build is counted once, when the list that recorded it submits.
    auto const built = ctx->metrics.stats() - before;
    CHECK(built[sg::stat::blas_builds] == 1);
    CHECK(built[sg::stat::tlas_builds] == 1);

    CHECK(blas->size_in_bytes() > 0);
    CHECK(blas->geometry_count() == 1);
    CHECK(!blas->is_expired());

    CHECK(tlas->size_in_bytes() > 0);
    CHECK(tlas->instance_count() == 1);
    CHECK(!tlas->is_expired());

    // Persistent: the handles outlive the epoch that built them.
    ctx->advance_epoch();
    co_await ctx->idle_completion();
    CHECK(!blas->is_expired());
    CHECK(!tlas->is_expired());
}

ASYNC_INVOCABLE_TEST("sg - a build takes a blas first once however many instances name it, and the next build takes it "
                     "anew",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    auto const verts = make_triangle_vertices(ctx);
    sg::blas_triangles tri;
    tri.vertices = verts;
    tri.vertex_count = 3;

    auto cmd = ctx->create_command_list();
    auto const a = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1));
    auto const b = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1));
    REQUIRE(a != nullptr);
    REQUIRE(b != nullptr);

    // what a backend asks of each instance: only the first naming a structure tracks it and keeps it alive
    auto const build = sg::impl::next_tlas_build();
    CHECK(sg::impl::first_take(*a, build));
    CHECK(!sg::impl::first_take(*a, build));
    CHECK(sg::impl::first_take(*b, build));
    CHECK(!sg::impl::first_take(*a, build));
    auto const next = sg::impl::next_tlas_build();
    CHECK(next != build);
    CHECK(sg::impl::first_take(*a, next));

    // a build naming each structure in several instances, interleaved, keeps them alive past the handles that made them
    sg::tlas_instance const instances[] = {{.blas = a}, {.blas = b}, {.blas = a}, {.blas = b}, {.blas = a}};
    auto const tlas = cmd->raytracing.build_tlas(instances);
    REQUIRE(tlas != nullptr);
    CHECK(tlas->instance_count() == 5);
    ctx->submit_command_list(cc::move(cmd));

    ctx->advance_epoch();
    co_await ctx->idle_completion();
    CHECK(!a->is_expired());
    CHECK(!b->is_expired());
    CHECK(!tlas->is_expired());
}

ASYNC_INVOCABLE_TEST("sg - a transient tlas lives in the epoch it was built in and expires with it, a persistent one "
                     "past it",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    auto const verts = make_triangle_vertices(ctx);
    sg::blas_triangles tri;
    tri.vertices = verts;
    tri.vertex_count = 3;

    auto cmd = ctx->create_command_list();
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1));
    REQUIRE(blas != nullptr);
    sg::tlas_instance const instances[] = {{.blas = blas}, {.blas = blas}};
    auto const transient
        = cmd->raytracing.build_tlas(instances, sg::accel_build_flag::fast_trace, sg::lifetime_scope::transient);
    auto const persistent = cmd->raytracing.build_tlas(instances);
    REQUIRE(transient != nullptr);
    REQUIRE(persistent != nullptr);
    ctx->submit_command_list(cc::move(cmd));

    CHECK(transient->instance_count() == 2);
    CHECK(transient->size_in_bytes() > 0);
    CHECK(persistent->scope() == sg::lifetime_scope::persistent);
    CHECK(!transient->is_expired());
    // dx12 and vulkan give a transient structure; another backend builds a persistent one and says so
    auto const is_transient = transient->scope() == sg::lifetime_scope::transient;
    if (ctx->backend() == sg::backend_kind::dx12 || ctx->backend() == sg::backend_kind::vulkan)
        CHECK(is_transient);

    ctx->advance_epoch();
    co_await ctx->idle_completion();
    CHECK(transient->is_expired() == is_transient);
    CHECK(!persistent->is_expired());
    CHECK(!blas->is_expired());
}

ASYNC_INVOCABLE_TEST("sg - builds a procedural (aabb) blas", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    // One AABB: 6 floats (min.xyz, max.xyz).
    float const aabb[6] = {0, 0, 0, 1, 1, 1};
    auto const buf = ctx->persistent.create_buffer_from_data(aabb, sg::buffer_usage::accel_structure_build_input).raw();

    sg::blas_aabbs g;
    g.aabbs = buf;
    g.aabb_count = 1;

    auto cmd = ctx->create_command_list();
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&g, 1));
    REQUIRE(blas != nullptr);
    ctx->submit_command_list(cc::move(cmd));

    CHECK(blas->size_in_bytes() > 0);
    CHECK(!blas->is_expired());

    // The build input was filled through ctx.upload, whose copy must not outlive the test.
    co_await ctx->idle_completion();
}

ASYNC_INVOCABLE_TEST("sg - a BLAS built into storage placed in a heap holds what blas_build_sizes_for reports, and its "
                     "placement is free again once its finalizer ran",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    auto const verts = make_triangle_vertices(ctx);
    auto const tri = sg::blas_triangles{.vertices = verts, .vertex_count = 3};
    float const aabb[6] = {0, 0, 0, 1, 1, 1};
    auto const box = sg::blas_aabbs{
        .aabbs = ctx->persistent.create_buffer_from_data(aabb, sg::buffer_usage::accel_structure_build_input).raw(),
        .aabb_count = 1};
    auto const triangle_sizes = ctx->blas_build_sizes_for(cc::span<sg::blas_triangles const>(&tri, 1));
    auto const box_sizes = ctx->blas_build_sizes_for(cc::span<sg::blas_aabbs const>(&box, 1));
    CHECK(triangle_sizes.storage_in_bytes > 0);
    CHECK(box_sizes.storage_in_bytes > 0);

    // both in one heap, each at an offset of its own past the heap's start
    auto const usage = sg::buffer_usage::accel_structure_storage;
    auto const heap = ctx->persistent.create_memory_heap(isize(4) << 20, sg::memory_heap_contents::buffers);
    auto const triangle_needs = heap->memory_requirements_for_buffer(triangle_sizes.storage_in_bytes, usage);
    auto const box_needs = heap->memory_requirements_for_buffer(box_sizes.storage_in_bytes, usage);
    auto const triangle_at = triangle_needs.alignment_in_bytes;
    auto const box_at = (triangle_at + triangle_needs.size_in_bytes + box_needs.alignment_in_bytes - 1)
                      / box_needs.alignment_in_bytes * box_needs.alignment_in_bytes;
    auto const triangle_storage
        = heap->acquire_allocation_for_buffer(triangle_sizes.storage_in_bytes, usage, triangle_at);
    auto const box_storage = heap->acquire_allocation_for_buffer(box_sizes.storage_in_bytes, usage, box_at);

    auto cmd = ctx->create_command_list();
    auto blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1),
                                           sg::accel_build_flag::fast_trace, 1, triangle_storage);
    auto const box_blas = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&box, 1),
                                                     sg::accel_build_flag::fast_trace, 1, box_storage);
    REQUIRE(blas != nullptr);
    REQUIRE(box_blas != nullptr);
    {
        // the TLAS holds the structures it was built over, so it goes before the BLAS can
        sg::tlas_instance const instances[] = {{.blas = blas}, {.blas = box_blas, .instance_id = 1}};
        auto const tlas = cmd->raytracing.build_tlas(instances);
        REQUIRE(tlas != nullptr);
        ctx->submit_command_list(cc::move(cmd));
    }
    CHECK(blas->size_in_bytes() <= triangle_sizes.storage_in_bytes);
    CHECK(box_blas->size_in_bytes() <= box_sizes.storage_in_bytes);
    if (ctx->backend() == sg::backend_kind::dx12 || ctx->backend() == sg::backend_kind::vulkan)
        CHECK(blas->size_in_bytes() == triangle_sizes.storage_in_bytes);

    // released, it reports so once no frame in flight reads it; its range is then the caller's to place again
    auto freed = cc::make_shared<cc::atomic<bool>>(false);
    blas->add_finalizer([freed] { freed->store(true); });
    blas = nullptr;
    for (auto epoch = 0; epoch < 4 && !freed->load(); ++epoch)
    {
        ctx->advance_epoch();
        co_await ctx->idle_completion();
    }
    CHECK(freed->load());

    auto again = ctx->create_command_list();
    auto const rebuilt = again->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1),
                                                      sg::accel_build_flag::fast_trace, 1, triangle_storage);
    CHECK(rebuilt != nullptr);
    ctx->submit_command_list(cc::move(again));
    co_await ctx->idle_completion();
}

ASYNC_INVOCABLE_TEST("sg - acceleration-structure builds validate their inputs", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    auto const verts = make_triangle_vertices(ctx);
    sg::blas_triangles tri;
    tri.vertices = verts;
    tri.vertex_count = 3;

    // fast_trace and fast_build are mutually exclusive.
    {
        auto cmd = ctx->create_command_list();
        CHECK_ASSERTS(cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1),
                                                 sg::accel_build_flag::fast_trace | sg::accel_build_flag::fast_build));
        ctx->drop_command_list(cc::move(cmd));
    }

    // instance_id must fit in 24 bits.
    {
        auto cmd = ctx->create_command_list();
        auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1));
        sg::tlas_instance inst;
        inst.blas = blas;
        inst.instance_id = 1u << 24; // one past the 24-bit max
        CHECK_ASSERTS(cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&inst, 1)));
        ctx->drop_command_list(cc::move(cmd));
    }

    // The build input was filled through ctx.upload, whose copy must not outlive the test.
    co_await ctx->idle_completion();
}

ASYNC_INVOCABLE_TEST("sg - builds record what the dispatch_rays hit-record check reads", (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");

    auto const verts = make_triangle_vertices(ctx);
    float const aabb[6] = {0, 0, 0, 1, 1, 1};
    auto const boxes = ctx->persistent.create_buffer_from_data(aabb, sg::buffer_usage::accel_structure_build_input).raw();

    auto const was_on = ctx->hit_record_checks();
    auto cmd = ctx->create_command_list();

    // The kind and the stride are recorded whatever the checks say, since the BLAS itself carries them.
    auto const tri = sg::blas_triangles{.vertices = verts, .vertex_count = 3};
    auto const triangles
        = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1), sg::accel_build_flag::fast_trace, 2);
    auto const box = sg::blas_aabbs{.aabbs = boxes, .aabb_count = 1};
    auto const procedural = cmd->raytracing.build_blas(cc::span<sg::blas_aabbs const>(&box, 1));
    REQUIRE(triangles != nullptr);
    REQUIRE(procedural != nullptr);
    CHECK(triangles->geometry() == sg::blas_geometry::triangles);
    CHECK(triangles->hit_record_stride() == 2);
    CHECK(procedural->geometry() == sg::blas_geometry::aabbs);
    CHECK(procedural->hit_record_stride() == 1);

    sg::tlas_instance const instances[2] = {
        {.blas = triangles, .hit_group_offset = 4},
        {.blas = procedural, .hit_group_offset = 9, .mask = 0x0F},
    };

    // A TLAS keeps its instances for the check only while the checks are on.
    ctx->set_hit_record_checks(true);
    auto const checked = cmd->raytracing.build_tlas(instances);
    ctx->set_hit_record_checks(false);
    auto const unchecked = cmd->raytracing.build_tlas(instances);
    ctx->set_hit_record_checks(was_on);
    ctx->submit_command_list(cc::move(cmd));

    auto const snapshot = sg::impl::instance_records_of(*checked);
    REQUIRE(snapshot != nullptr);
    auto const& records = *snapshot;
    REQUIRE(records.size() == 2);
    CHECK(records[0].blas == triangles);
    CHECK(records[0].hit_group_offset == 4u);
    CHECK(records[1].blas == procedural);
    CHECK(records[1].hit_group_offset == 9u);
    CHECK(records[1].mask == 0x0F);
    CHECK(sg::impl::instance_records_of(*unchecked) == nullptr);

    co_await ctx->idle_completion();
}

ASYNC_INVOCABLE_TEST("sg - a staging group's snapshot carries the tlases it binds to the hit-record check",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!raytracing_supported(ctx))
        SKIP("ray tracing not supported on this backend/device");
    if (!ctx->supports(sg::feature::binding_arrays))
        SKIP("this backend has no staging binding groups");

    auto const verts = make_triangle_vertices(ctx);
    auto const was_on = ctx->hit_record_checks();
    ctx->set_hit_record_checks(true);

    auto cmd = ctx->create_command_list();
    auto const tri = sg::blas_triangles{.vertices = verts, .vertex_count = 3};
    auto const blas = cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&tri, 1));
    auto const instance = sg::tlas_instance{.blas = blas};
    auto const tlas = cmd->raytracing.build_tlas(cc::span<sg::tlas_instance const>(&instance, 1));
    ctx->submit_command_list(cc::move(cmd));

    sg::binding const b
        = {.name = "Scene", .space = 0, .index = 0, .count = 1, .type = sg::binding_type::acceleration_structure};
    auto const layout = ctx->uncached.create_binding_group_layout(cc::span<sg::binding const>(&b, 1));
    auto const staging = ctx->persistent.create_staging_binding_group(layout);
    ctx->set_hit_record_checks(was_on);

    staging->set_binding("Scene", tlas->as_view());
    auto const bound = staging->snapshot();
    REQUIRE(sg::impl::tlases_of(*bound).size() == 1);
    CHECK(sg::impl::tlases_of(*bound)[0] == tlas);

    // the null acceleration structure is a view like any other, and names no tlas to check
    staging->set_binding("Scene", sg::tlas_view{});
    CHECK(sg::impl::tlases_of(*staging->snapshot()).empty());

    co_await ctx->idle_completion();
}

INVOCABLE_TEST("sg - a shader table of no ray type is refused before any backend sees it",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    auto const table = ctx->uncached.try_create_raytracing_shader_table({.ray_count = 0});
    REQUIRE(table.has_error());
    CHECK(table.error().to_string().contains("ray_count must be >= 1"));
}

INVOCABLE_TEST("sg - implementation_of answers absent exactly for a feature the context lacks",
               (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    for (auto const f : sg::k_all_features)
        CHECK((ctx->implementation_of(f) == sg::feature_implementation::absent) == !ctx->supports(f))
            .context(cc::string(sg::to_string(f)));
}

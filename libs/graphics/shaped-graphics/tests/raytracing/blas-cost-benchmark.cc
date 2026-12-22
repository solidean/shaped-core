#include "../backends/sg_backends.hh"

#include <clean-core/algorithm/sort.hh>
#include <clean-core/common/time.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/record/log.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/raytracing.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/memory/memory_heap.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>

using namespace cc::primitive_defines;

// What a frame of deforming meshes costs the CPU: 60 meshes of 5000 triangles each, rebuilt or refit every frame.
//
// Only the recording of the 60 calls is timed, never the GPU's work or the submit.
// Each variant reports the median and the 90th percentile of a call's share of its frame, over the frames run.

namespace
{
constexpr int mesh_count = 60;
constexpr int grid_side = 50; // 50 × 50 quads, two triangles each: 5000 triangles
constexpr int frame_count = 60;

enum class variant
{
    build,           ///< build_blas with fast_build, every frame
    build_updatable, ///< build_blas with fast_build and allow_update, every frame
    build_placed,    ///< build_blas with fast_build, every frame, into storage placed in heaps made once
    refit,           ///< refit_blas of BLASes built once with fast_build and allow_update
};

char const* name_of(variant v)
{
    switch (v)
    {
    case variant::build:
        return "build_blas fast_build";
    case variant::build_updatable:
        return "build_blas fast_build | allow_update";
    case variant::build_placed:
        return "build_blas fast_build, placed";
    case variant::refit:
        return "refit_blas";
    }
    return "?";
}

struct mesh_inputs
{
    sg::raw_buffer_handle vertices;
    sg::raw_buffer_handle indices;
};

/// One grid mesh's vertices and indices, each mesh in buffers of its own as a skinned mesh's would be.
mesh_inputs make_mesh(sg::context& ctx, int k)
{
    auto positions = cc::vector<float>();
    for (auto y = 0; y <= grid_side; ++y)
        for (auto x = 0; x <= grid_side; ++x)
            for (auto const f : {float(x), float(y), float(k)})
                positions.push_back(f);
    auto indices = cc::vector<u32>();
    for (auto y = 0; y < grid_side; ++y)
        for (auto x = 0; x < grid_side; ++x)
        {
            auto const at = u32(y * (grid_side + 1) + x);
            auto const up = at + u32(grid_side + 1);
            for (auto const i : {at, at + 1, up, at + 1, up + 1, up})
                indices.push_back(i);
        }
    auto const usage = sg::buffer_usage::accel_structure_build_input;
    return {.vertices = ctx.persistent.create_buffer_from_data(cc::span<float const>(positions), usage).raw(),
            .indices = ctx.persistent.create_buffer_from_data(cc::span<u32 const>(indices), usage).raw()};
}

sg::blas_triangles geometry_of(mesh_inputs const& mesh)
{
    return {.vertices = mesh.vertices,
            .vertex_count = (grid_side + 1) * (grid_side + 1),
            .indices = mesh.indices,
            .index_count = grid_side * grid_side * 6};
}

/// Runs `frame_count` frames of `v` and returns each frame's recording time per call, in seconds.
cc::shared_async<cc::vector<double>> run_frames(sg::context_handle ctx, cc::vector<mesh_inputs> const& meshes, variant v)
{
    auto const updatable = sg::accel_build_flag::fast_build | sg::accel_build_flag::allow_update;
    auto blases = cc::vector<sg::blas_handle>();
    if (v == variant::refit)
    {
        auto cmd = ctx->create_command_list();
        for (auto const& mesh : meshes)
        {
            auto const g = geometry_of(mesh);
            blases.push_back(cmd->raytracing.build_blas(cc::span<sg::blas_triangles const>(&g, 1), updatable));
        }
        (void)ctx->submit_command_list(cc::move(cmd));
    }

    // three frames' placements, each mesh at an offset of its own, so a frame never places over one still in flight
    auto placements = cc::vector<sg::allocation_info>();
    auto heaps = cc::vector<sg::memory_heap_handle>();
    if (v == variant::build_placed)
    {
        auto const g = geometry_of(meshes[0]);
        auto const bytes
            = ctx->blas_build_sizes_for(cc::span<sg::blas_triangles const>(&g, 1), sg::accel_build_flag::fast_build)
                  .storage_in_bytes;
        auto const usage = sg::buffer_usage::accel_structure_storage;
        for (auto h = 0; h < 3; ++h)
        {
            auto const probe = ctx->persistent.create_memory_heap(isize(1) << 20, sg::memory_heap_contents::buffers);
            auto const needs = probe->memory_requirements_for_buffer(bytes, usage);
            auto const slot = (needs.size_in_bytes + needs.alignment_in_bytes - 1) / needs.alignment_in_bytes
                            * needs.alignment_in_bytes;
            auto const heap = ctx->persistent.create_memory_heap(slot * meshes.size(), sg::memory_heap_contents::buffers);
            for (auto i = 0; i < meshes.size(); ++i)
                placements.push_back(heap->acquire_allocation_for_buffer(bytes, usage, slot * i));
            heaps.push_back(heap);
        }
    }

    auto per_call = cc::vector<double>();
    for (auto frame = 0; frame < frame_count; ++frame)
    {
        auto cmd = ctx->create_command_list();
        auto built = cc::vector<sg::blas_handle>();
        auto const start = cc::current_time_steady_secs();
        for (auto i = 0; i < meshes.size(); ++i)
        {
            auto const g = geometry_of(meshes[i]);
            auto const one = cc::span<sg::blas_triangles const>(&g, 1);
            if (v == variant::refit)
                cmd->raytracing.refit_blas(*blases[i], one);
            else if (v == variant::build_placed)
                built.push_back(cmd->raytracing.build_blas(one, sg::accel_build_flag::fast_build, 1,
                                                           placements[(frame % 3) * meshes.size() + i]));
            else
                built.push_back(cmd->raytracing.build_blas(
                    one, v == variant::build ? sg::accel_build_flags(sg::accel_build_flag::fast_build) : updatable));
        }
        per_call.push_back((cc::current_time_steady_secs() - start) / double(meshes.size()));
        (void)ctx->submit_command_list(cc::move(cmd));
        ctx->advance_epoch();
        co_await ctx->epochs_in_flight_completion(1);
    }
    co_await ctx->idle_completion();
    co_return per_call;
}
} // namespace

ASYNC_BENCHMARK("sg raytracing - the CPU cost of rebuilding or refitting 60 deforming meshes a frame")
{
    for (auto const& factory : sg_test::context_factories())
    {
        auto created = factory.create();
        if (created.has_error())
            continue; // no device for this backend on this machine
        auto const ctx = created.value();
        auto probe = ctx->create_command_list();
        auto const supported = probe->raytracing.is_supported();
        ctx->drop_command_list(cc::move(probe));
        if (!supported)
            continue;

        auto meshes = cc::vector<mesh_inputs>();
        for (auto k = 0; k < mesh_count; ++k)
            meshes.push_back(make_mesh(*ctx, k));

        for (auto const v : {variant::build, variant::build_updatable, variant::build_placed, variant::refit})
        {
            auto times = co_await run_frames(ctx, meshes, v);
            cc::sort(times);
            CC_LOG_INFO("{} {}: {:.1f} µs a call (median), {:.1f} µs (p90), over {} frames of {} calls",
                        factory.backend, name_of(v), times[times.size() / 2] * 1e6, times[times.size() * 9 / 10] * 1e6,
                        times.size(), mesh_count);
        }
        co_await ctx->idle_completion();
    }
}

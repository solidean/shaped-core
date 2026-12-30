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
#include <shaped-graphics/raytracing/acceleration_structure.hh>

using namespace cc::primitive_defines;

// Many BLASes in one list, a build_blas each against one build_blases, at sizes a streamed world uploads.

namespace
{
/// A rolling surface of `triangles` triangles, unindexed.
cc::vector<float> surface(int triangles)
{
    auto out = cc::vector<float>();
    auto const add = [&](int x, int z)
    {
        out.push_back(float(x));
        out.push_back(float((x * 7 + z * 13) % 11) * 0.1f);
        out.push_back(float(z));
    };
    for (auto i = 0; i < triangles / 2; ++i)
    {
        auto const x = i % 32;
        auto const z = i / 32;
        add(x, z), add(x + 1, z), add(x, z + 1);
        add(x + 1, z), add(x + 1, z + 1), add(x, z + 1);
    }
    return out;
}

/// The median of `rounds` lists of `builds`, from each one's submission to the GPU done with it, in milliseconds.
cc::shared_async<double> build_all(sg::context_handle ctx, cc::vector<sg::blas_build> const& builds, bool together)
{
    constexpr auto rounds = 21;
    auto times = cc::vector<double>();
    for (auto r = 0; r < rounds; ++r)
    {
        auto cmd = ctx->create_command_list();
        auto built = cc::vector<sg::blas_handle>();
        if (together)
            built = cmd->raytracing.build_blases(builds);
        else
            for (auto const& b : builds)
                built.push_back(cmd->raytracing.build_blas(b.geometries, b.flags));
        auto const start = cc::current_time_steady_secs();
        ctx->submit_command_list(cc::move(cmd));
        ctx->advance_epoch();
        co_await ctx->idle_completion();
        times.push_back((cc::current_time_steady_secs() - start) * 1e3);
    }
    cc::sort(times);
    co_return times[rounds / 2];
}
} // namespace

ASYNC_BENCHMARK("sg blas builds - a list of many, one build_blas each against one build_blases")
{
    for (auto const& factory : sg_test::context_factories())
    {
        auto created = factory.create();
        if (created.has_error())
            continue; // no device for this backend on this machine
        auto const ctx = created.value();
        if (!ctx->supports(sg::feature::ray_query))
            continue;

        for (auto const [count, triangles] :
             {cc::pair{256, 64}, cc::pair{128, 2500}, cc::pair{32, 2500}, cc::pair{16, 40000}})
        {
            auto const input = ctx->persistent.create_buffer_from_data(surface(triangles),
                                                                       sg::buffer_usage::accel_structure_build_input);
            auto const geometry = sg::blas_triangles{.vertices = input.raw(), .vertex_count = triangles * 3};
            for (auto const compacts : {true, false})
            {
                auto flags = sg::accel_build_flags(sg::accel_build_flag::fast_trace);
                if (compacts)
                    flags |= sg::accel_build_flag::allow_compaction;
                auto builds = cc::vector<sg::blas_build>();
                for (auto i = 0; i < count; ++i)
                    builds.push_back({.geometries = cc::span<sg::blas_triangles const>(&geometry, 1), .flags = flags});
                auto const each = co_await build_all(ctx, builds, false);
                auto const at_once = co_await build_all(ctx, builds, true);
                CC_LOG_INFO("{} {} of {} triangles{}: {:.2f} ms with a build_blas each, {:.2f} ms with one "
                            "build_blases",
                            factory.backend, count, triangles, compacts ? ", compacting" : "", each, at_once);
            }
        }
        co_await ctx->idle_completion();
    }
}

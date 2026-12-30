#include "../backends/sg_backends.hh"

#include <clean-core/common/utility.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/bench/run.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>

using namespace cc::primitive_defines;

// How fast the CPU writes a rebar buffer, against a memcpy into ordinary memory, in bytes per second.
//
// A whole-buffer write is the pattern write combining rewards; past the last-level cache it runs at about half the memcpy.
// Below that the memcpy stays in cache, which no write over the bus can match.
// The scattered pattern, 16 bytes every 256, is the one rebar_buffer.hh warns against; its rate counts the bytes written.
//
// **The rate is the PCIe link's, and an idle laptop GPU parks its link at Gen1**, which caps a write near 1.4 GB/s.
// The GPU-busy variant clears a scratch buffer meanwhile, which raises the link to Gen4 for a few seconds after it.
// Measured on an RTX 5070 Laptop GPU, Gen4 x8: 10.9 GB/s busy, 1.4 GB/s idle, against 19 GB/s into system memory.
// So a whole run's numbers depend on its order: a section that follows the busy variant inherits its fast link.

namespace
{
constexpr isize scatter_stride = 256;
constexpr isize scatter_bytes = 16;

void bench_size(sg::context& ctx, cc::string_view backend, isize size_in_bytes)
{
    auto const count = size_in_bytes / 4;
    auto source = cc::vector<u32>();
    for (auto i = isize(0); i < count; ++i)
        source.push_back(u32(i) * 2654435761u);
    auto system = cc::vector<u32>::create_filled(count, 0u);
    auto const buffer = ctx.persistent.create_rebar_buffer<u32>(count, sg::buffer_usage::readonly_buffer);

    nx::bench::run(cc::format("{} {} KiB memcpy to system memory", backend, size_in_bytes / 1024),
                   [&](nx::bench::iteration& it)
                   {
                       cc::memcpy(system.data(), source.data(), size_t(size_in_bytes));
                       nx::bench::sink(system.data());
                       it.items(size_in_bytes);
                   });
    nx::bench::run(cc::format("{} {} KiB rebar write, whole", backend, size_in_bytes / 1024),
                   [&](nx::bench::iteration& it)
                   {
                       buffer.write(0, source);
                       it.items(size_in_bytes);
                   });
    nx::bench::run(cc::format("{} {} KiB rebar write, 16 B every 256 B", backend, size_in_bytes / 1024),
                   [&](nx::bench::iteration& it)
                   {
                       auto const elements = scatter_bytes / 4;
                       auto const span = cc::span<u32 const>(source.data(), elements);
                       for (auto at = isize(0); at + scatter_bytes <= size_in_bytes; at += scatter_stride)
                           buffer.write(at / 4, span);
                       it.items(size_in_bytes / scatter_stride * scatter_bytes);
                   });
}

// Clears a scratch buffer over and over, which keeps the GPU busy, and a laptop's PCIe link out of its idle speed.
// The scratch buffer needs readwrite_buffer: without a UAV, dx12 fills a buffer through an upload of its whole size.
void occupy_gpu(sg::context& ctx, sg::raw_buffer_handle const& scratch, int fills)
{
    auto cmd = ctx.create_command_list();
    for (auto i = 0; i < fills; ++i)
        cmd->copy.fill_buffer({.dst = scratch, .value = u32(i)});
    (void)ctx.submit_command_list(cc::move(cmd));
}

void bench_while_busy(sg::context& ctx, cc::string_view backend)
{
    constexpr isize size_in_bytes = isize(64) * 1024 * 1024;
    auto source = cc::vector<u32>::create_filled(size_in_bytes / 4, 0x5a5a5a5au);
    auto const buffer = ctx.persistent.create_rebar_buffer<u32>(size_in_bytes / 4, sg::buffer_usage::readonly_buffer);
    auto const scratch = ctx.persistent.create_raw_buffer(
        isize(256) * 1024 * 1024, sg::buffer_usage::copy_dst | sg::buffer_usage::readwrite_buffer);
    occupy_gpu(ctx, scratch, 4000);
    nx::bench::run(cc::format("{} 65536 KiB rebar write, whole, GPU busy", backend), {.no_baseline = true},
                   [&](nx::bench::iteration& it)
                   {
                       buffer.write(0, source);
                       it.items(size_in_bytes);
                   });
}
} // namespace

ASYNC_BENCHMARK("sg rebar - CPU write throughput into a rebar buffer, against system memory")
{
    for (auto const& factory : sg_test::context_factories())
    {
        auto created = factory.create();
        if (created.has_error())
            continue; // no device for this backend on this machine
        auto const ctx = created.value();
        if (!ctx->supports(sg::feature::rebar))
            continue;
        for (auto const size : {isize(64) * 1024, isize(1024) * 1024, isize(16) * 1024 * 1024, isize(64) * 1024 * 1024})
            bench_size(*ctx, factory.backend, size);
        bench_while_busy(*ctx, factory.backend);
        co_await ctx->idle_completion();
    }
}

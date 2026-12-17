#include "metal-test-common.hh"
#include "sgl-fixture.hh"

#include <clean-core/common/time.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/string/format.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/binding/compiled_shader.hh>

// Async transfers behind a direct queue with seconds of work ahead of the list they wait for.

namespace mtl = sg::backend::metal;
using namespace cc::primitive_defines;

namespace
{
namespace kernels = mtl::test::shaders::kernels;

constexpr auto k_count = 64;
constexpr auto k_size_in_bytes = k_count * isize(sizeof(u32));

[[nodiscard]] cc::vector<byte> bytes_of(u32 value)
{
    auto const values = cc::vector<u32>::create_filled(k_count, value);
    return cc::vector<byte>::create_copy_of(cc::as_bytes(cc::span<u32 const>(values)));
}

/// The values of `bytes` that are not `expected`.
[[nodiscard]] int count_wrong(cc::span<byte const> bytes, u32 expected)
{
    REQUIRE(bytes.size() == k_size_in_bytes);
    auto const* const values = reinterpret_cast<u32 const*>(bytes.data());
    auto wrong = 0;
    for (auto i = 0; i < k_count; ++i)
        wrong += values[i] == expected ? 0 : 1;
    return wrong;
}
} // namespace

// The GPU's watchdog ends a queue wait after about 4 s and runs what waited, with no error.
// So a thorough run keeps the direct queue busy for longer than that, and a default one checks the order alone.
ASYNC_TEST("sg metal - an async transfer waits for its resource's last list, however long the queue ahead of it is",
           exclusive("slib-shader-library"))
{
    auto const ctx = mtl::test::make_context();
    if (ctx == nullptr)
        SKIP("no metal 4 device on this host");

    auto const shader = co_await mtl::test::sgl_shader(*ctx, kernels::work_main);
    auto layout = ctx->create_metal_binding_group_layout(shader.bindings, {}, sg::lifetime_scope::persistent);
    REQUIRE(layout.has_value());
    auto pipeline_layout_desc = sg::pipeline_layout_description{};
    pipeline_layout_desc.groups.push_back(layout.value());
    auto pipeline_layout = ctx->create_metal_pipeline_layout(pipeline_layout_desc, sg::lifetime_scope::persistent);
    REQUIRE(pipeline_layout.has_value());
    auto pipeline = ctx->create_metal_compute_pipeline({.shader = shader, .layout = pipeline_layout.value()},
                                                       sg::lifetime_scope::persistent);
    REQUIRE(pipeline.has_value()).context(pipeline.has_error() ? pipeline.error().to_string() : cc::string());

    auto const make_buffer = [&]
    {
        return ctx->persistent.create_raw_buffer(k_size_in_bytes, sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst
                                                                      | sg::buffer_usage::readwrite_buffer);
    };
    auto const busy = make_buffer();      // what keeps the queue busy, and nothing else touches
    auto const read_back = make_buffer(); // written by the last list, then downloaded
    auto const replaced = make_buffer();  // read by the last list, then uploaded over
    auto const copy_before = make_buffer();
    auto const copy_after = make_buffer();

    // Adds `dispatches` to every value of `buffer`, one dispatch after the other.
    auto const record_work = [&](sg::command_list& cmd, sg::raw_buffer_handle const& buffer, int dispatches)
    {
        auto const view = sg::named_view{
            .name = "worked.values",
            .view = buffer->as_raw_readwrite({.offset = 0, .size = k_size_in_bytes}, isize(sizeof(u32)))};
        auto group = ctx->create_metal_binding_group(layout.value(), cc::span<sg::named_view const>(&view, 1), {},
                                                     sg::lifetime_scope::persistent);
        REQUIRE(group.has_value());
        cmd.compute.bind_pipeline(*pipeline.value());
        cmd.compute.bind_group(0, *group.value());
        for (auto i = 0; i < dispatches; ++i)
            cmd.compute.dispatch_groups(k_count, 1, 1);
    };

    {
        auto cmd = ctx->create_command_list();
        for (auto const& buffer : {busy, read_back, replaced})
            cmd->upload.bytes_to_buffer(buffer, bytes_of(1));
        ctx->submit_command_list(cc::move(cmd));
        co_await ctx->idle_completion();
    }

    // One list times the GPU, and then as many follow as fill the time wanted.
    constexpr auto k_dispatches_per_list = 10;
    auto const submit_work = [&]
    {
        auto cmd = ctx->create_command_list();
        record_work(*cmd, busy, k_dispatches_per_list);
        ctx->submit_command_list(cc::move(cmd));
    };
    auto start = cc::current_time_steady_secs();
    submit_work();
    co_await ctx->idle_completion();
    auto const secs_per_list = cc::current_time_steady_secs() - start;
    auto const busy_for = nx::is_thorough() ? 6.0 : 0.2;
    auto const lists = cc::clamp(int(busy_for / secs_per_list), 1, 1000);

    start = cc::current_time_steady_secs();
    for (auto i = 0; i < lists; ++i)
        submit_work();

    auto last = ctx->create_command_list();
    record_work(*last, read_back, 1);
    last->copy.buffer_data_region<u32>({.src = replaced, .dst = copy_before, .count = k_count});
    ctx->submit_command_list(cc::move(last));

    auto const downloaded = ctx->download.bytes_from_buffer(read_back, 0, k_size_in_bytes);
    ctx->upload.bytes_to_buffer(replaced, cc::make_pinned_data(bytes_of(7)));

    auto after = ctx->create_command_list();
    after->copy.buffer_data_region<u32>({.src = replaced, .dst = copy_after, .count = k_count});
    auto const before_bytes = after->download.bytes_from_buffer(copy_before, 0, k_size_in_bytes);
    auto const after_bytes = after->download.bytes_from_buffer(copy_after, 0, k_size_in_bytes);
    ctx->submit_command_list(cc::move(after));

    CHECK(count_wrong(co_await downloaded.bytes(), 2) == 0).context("the download ran before the list that writes");
    auto const waited = cc::current_time_steady_secs() - start;
    CHECK(count_wrong(co_await before_bytes.bytes(), 1) == 0).context("the upload ran before the list that reads");
    CHECK(count_wrong(co_await after_bytes.bytes(), 7) == 0).context("the list after the upload ran before it");
    if (nx::is_thorough())
        CHECK(waited > 4.5).context(cc::format("the queue was busy for only {:.1f} s, too short to prove anything", waited));

    co_await ctx->idle_completion();
    CHECK(!ctx->is_device_lost());
}

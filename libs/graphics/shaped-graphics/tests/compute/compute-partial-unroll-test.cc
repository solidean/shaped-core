#include "../shaders/shader_fixtures.hh"

#include <clean-core/container/vector.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <sg_test_sgl_shaders.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/compute/compute_pipeline.hh>
#include <shaped-graphics/context/context.hh>

using namespace cc::primitive_defines;

namespace shaders = sg::test::sgl_shaders;

namespace
{
constexpr i64 k_int_max = 2147483647;
constexpr i64 k_int_min = -2147483647 - 1;

/// What `walk_ranges` writes for a loop over `values`, counted on the host: the values in order, each
/// folded into the hash, at most `cap` of them; `skip_ones` skips the values whose low two bits are 1.
u32 hashed(cc::vector<i64> const& values, isize cap, bool skip_ones)
{
    auto h = u32(0);
    auto seen = isize(0);
    for (auto const v : values)
    {
        if (seen == cap)
            break;
        ++seen;
        if (skip_ones && (v & 3) == 1)
            continue;
        h = h * 31u + u32(i32(v));
    }
    return h;
}

/// The first `limit` values of `first ..= last`, of `first ..< last` where `below`, at most.
cc::vector<i64> range_values(i64 first, i64 last, bool below, isize limit)
{
    auto out = cc::vector<i64>();
    auto const end = below ? last - 1 : last;
    for (auto v = first; v <= end && out.size() < limit; ++v)
        out.push_back(v);
    return out;
}

/// `(first ..= last).by(3).reversed`, at most `limit` values.
cc::vector<i64> walk_values(i64 first, i64 last, isize limit)
{
    auto out = cc::vector<i64>();
    if (first > last)
        return out;
    auto const steps = (last - first) / 3;
    for (auto k = steps; k >= 0 && out.size() < limit; --k)
        out.push_back(first + k * 3);
    return out;
}
} // namespace

ASYNC_INVOCABLE_TEST("sg - an SGL loop unrolled in part by @unroll(n) runs every value once, in order, as the loop "
                     "without it does (CHK-578)",
                     (sg::context_handle const& ctx))
{
    REQUIRE(ctx != nullptr);
    if (!sg_test::shaders_reach(*ctx))
        SKIP("no compiler builds this binary's shaders into a format this context accepts");

    auto const pipeline = co_await shaders::partial_unroll::walk_ranges.acquire_pipeline(*ctx);
    auto const layout = ctx->cached.acquire_binding_group_layout<shaders::partial_unroll::partial_unroll>();

    // every count from none to 20, the ends of the int range, empty ranges (of `..<` alone), and the whole range
    auto pairs = cc::vector<i64>();
    auto const add = [&](i64 a, i64 b)
    {
        pairs.push_back(a);
        pairs.push_back(b);
    };
    for (auto count = 0; count <= 20; ++count)
        add(-9, -10 + count);
    for (auto back = 0; back <= 12; ++back)
        add(k_int_max - back, k_int_max);
    for (auto ahead = 0; ahead <= 12; ++ahead)
        add(k_int_min, k_int_min + ahead);
    add(5, 4);
    add(5, -100);
    add(k_int_max, k_int_min);
    add(k_int_min + 1, k_int_min);
    add(k_int_min, k_int_max);
    add(k_int_min, k_int_max - 1);
    add(-1, k_int_max);
    add(1000, 1100);
    auto const threads = pairs.size() / 2;
    // a whole workgroup of threads, the ones past the pairs over empty ranges
    while (pairs.size() / 2 % 64 != 0)
        add(1, 0);

    auto bounds = cc::vector<i32>();
    for (auto const v : pairs)
        bounds.push_back(i32(v));
    auto const groups = bounds.size() / 2;
    auto const bound_buffer = ctx->persistent.create_buffer_from_data(bounds, sg::buffer_usage::readonly_buffer);
    auto const results = ctx->persistent.create_buffer_from_data(
        cc::vector<u32>::create_defaulted(groups * 8), sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    auto cmd = ctx->create_command_list();
    auto const group = ctx->transient.create_binding_group(*cmd, layout,
                                                           shaders::partial_unroll::partial_unroll{
                                                               .bounds = bound_buffer.as_readonly_buffer(),
                                                               .results = results.as_readwrite_buffer(),
                                                           });
    cmd->compute.bind_pipeline(*pipeline);
    cmd->compute.bind_group(0, *group);
    cmd->compute.dispatch_threads(u32(groups));
    auto const future = cmd->download.data_from_buffer(results);
    ctx->submit_command_list(cc::move(cmd));

    auto const data = co_await future.data();
    REQUIRE(data.size() == groups * 8);
    for (auto t = isize(0); t < threads; ++t)
    {
        auto const a = pairs[t * 2];
        auto const b = pairs[t * 2 + 1];
        auto const* r = &data[t * 8];
        // each unrolled loop gives what the loop without the attribute gives, and what the host counts
        CHECK(r[2] == r[3]).dump("a", a).dump("b", b);
        CHECK(r[2] == hashed(range_values(a, b, true, 64), 64, false)).dump("a", a).dump("b", b);
        // a `..=` range whose first is past its last has no value (EVAL-101), and nothing tests it, so an empty pair
        // judges the `..<` loops alone
        if (a > b)
            continue;
        CHECK(r[0] == r[1]).dump("a", a).dump("b", b);
        CHECK(r[4] == r[5]).dump("a", a).dump("b", b);
        CHECK(r[6] == r[7]).dump("a", a).dump("b", b);
        CHECK(r[0] == hashed(range_values(a, b, false, 64), 64, false)).dump("a", a).dump("b", b);
        CHECK(r[6] == hashed(range_values(a, b, false, 40), 40, true)).dump("a", a).dump("b", b);
        // a walk whose bounds lie more than the largest int apart is an older open question of walks, with or without
        // the attribute (one over more values runs none, an empty one may run some), so it is judged by the loop alone
        if (b - a < k_int_max && a - b < k_int_max)
            CHECK(r[4] == hashed(walk_values(a, b, 64), 64, false)).dump("a", a).dump("b", b);
    }
}

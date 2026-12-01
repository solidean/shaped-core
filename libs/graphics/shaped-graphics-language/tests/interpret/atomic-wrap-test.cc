#include "../check/check-test-support.hh"

#include <shaped-graphics-language/check/dump.hh>
#include <shaped-graphics-language/interpret/interpret.hh>

using namespace sgl_test;
using namespace sgl::check;

// EVAL-93: an atomic's add and subtract of a signed integer wrap, as every target's atomics do, an exception to
// EVAL-150. That holds through the prelude's stand-ins for an atomic on a nonuniform element of a binding array, which a
// device with `nonuniform_atomic_workaround` compiles to (EMIT-266): a compare-exchange loop of each lane's own, or a
// leader's update for a round of a subgroup, both of which compute the sum in uint.

namespace
{
constexpr cc::string_view k_source = "require binding_arrays\n"
                                     "\n"
                                     "binding regions:\n"
                                     "    lowest: mut buffer[atomic[int]][2]\n"
                                     "    picks: buffer[int]\n"
                                     "    results: mut buffer[int]\n"
                                     "\n"
                                     "@compute(1) fun bump(@thread_id id: int3){regions}:\n"
                                     "    let i = regions.picks[id.x]\n"
                                     "    regions.results[0] = regions.lowest[nonuniform i][0].add(1)\n"
                                     "    regions.results[1] = regions.lowest[nonuniform i][1].subtract(1)\n";

symbol_id binding_named(checked_module const& m, cc::string_view name)
{
    for (auto i = isize(0); i < m.symbols.size(); ++i)
        if (m.symbols[i].kind == symbol_kind::binding && m.symbols[i].name == name)
            return symbol_id(i);
    return symbol_id::none;
}

/// The leaves of the buffer at `member` and `element` of `regions` once `bump` ran with element 1 of `lowest` holding
/// the largest int then the most negative one, on a device whose features are `device`.
struct ran
{
    cc::vector<i32> lowest;
    cc::vector<i32> results;
    /// The entry point's flat tree, which says which form its atomics took.
    cc::string tree;
};

ran run_bump(feature_set const& device)
{
    auto const checked
        = check_sources(read_prelude(), k_source, compile_target{.api = graphics_api::dx12, .device_features = device});
    REQUIRE(reports_of(checked) == "");
    REQUIRE(checked.module.entry_points.size() == 1);
    auto const& entry = checked.module.entry_points[0];
    auto const regions = binding_named(checked.module, "regions");
    REQUIRE(is_valid(regions));

    auto inputs = run_inputs{.parameter = zero_value(checked.module, entry.input)};
    auto lowest = buffer_contents{.binding = regions, .member = 0, .element = 1};
    lowest.leaves.push_back(scalar::of(2147483647));
    lowest.leaves.push_back(scalar::of(-2147483647 - 1));
    inputs.buffers.push_back(cc::move(lowest));
    inputs.buffers.push_back({.binding = regions, .member = 0, .element = 0, .leaves = {scalar::of(0), scalar::of(0)}});
    inputs.buffers.push_back({.binding = regions, .member = 1, .leaves = {scalar::of(1)}});
    inputs.buffers.push_back({.binding = regions, .member = 2, .leaves = {scalar::of(0), scalar::of(0)}});

    // a leader's round is subgroup operations in a loop, which the run settles over rounds (EVAL-143), each round of
    // a few hundred steps, so a small fuel keeps an unsettled round from running the default million
    auto const o = interpret(checked.module, entry, inputs, {.fuel = 20'000});
    REQUIRE(o.status == run_status::ok).dump("detail", o.detail);
    auto result = ran{.tree = dump_entry_point(checked.module, entry)};
    for (auto const& b : o.buffers)
    {
        if (b.binding != regions)
            continue;
        if (b.member == 0 && b.element == 1)
            for (auto const& leaf : b.leaves)
                result.lowest.push_back(leaf.as_int());
        if (b.member == 2)
            for (auto const& leaf : b.leaves)
                result.results.push_back(leaf.as_int());
    }
    return result;
}

void check_wrapped(ran const& r)
{
    REQUIRE(r.lowest.size() == 2);
    REQUIRE(r.results.size() == 2);
    // the largest int plus 1 is the most negative one, and the most negative one less 1 the largest
    CHECK(r.lowest[0] == -2147483647 - 1);
    CHECK(r.lowest[1] == 2147483647);
    CHECK(r.results[0] == 2147483647);
    CHECK(r.results[1] == -2147483647 - 1);
}
} // namespace

TEST("sgl interpret - an atomic add and subtract of an int wrap past its ends (EVAL-93)")
{
    auto const r = run_bump({});
    CHECK(!r.tree.contains("compare_exchange")).dump("tree", r.tree);
    check_wrapped(r);
}

TEST("sgl interpret - the stand-in of a nonuniform atomic wraps as the atomic does, a lane's loop and a leader's round "
     "alike (EVAL-93)")
{
    auto lane = feature_set();
    lane.set(feature::binding_arrays);
    lane.set(feature::nonuniform_atomic_workaround);
    auto const by_lane = run_bump(lane);
    CHECK(by_lane.tree.contains("compare_exchange")).dump("tree", by_lane.tree);
    check_wrapped(by_lane);

    auto leader = lane;
    leader.set(feature::subgroups);
    auto const by_leader = run_bump(leader);
    CHECK(by_leader.tree.contains("subgroup_exclusive_add")).dump("tree", by_leader.tree);
    check_wrapped(by_leader);
}

#include "pipeline.hh"

#include <clean-core/common/asserts.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/ir/dxil/dxil.hh>
#include <shaped-graphics-language/ir/lower.hh>
#include <shaped-graphics-language/ir/passes.hh>
#include <shaped-graphics-language/ir/simplify.hh>
#include <shaped-graphics-language/ir/spirv/spirv.hh>
#include <shaped-graphics-language/ir/ssa.hh>
#include <shaped-graphics-language/ir/verify.hh>


using namespace sgl;
using namespace sgl::ir;

namespace
{
/// A pass's mistake stops here, where assertions are on, rather than reaching a driver.
void assert_whole([[maybe_unused]] program const& p,
                  [[maybe_unused]] control_flow flow,
                  [[maybe_unused]] cc::string_view after)
{
#if CC_ASSERT_ENABLED
    auto const wrong = verify(p, flow);
    CC_ASSERTS(!wrong.has_value(), cc::format("the program after {} of '{}': {}", after, p.entry_name,
                                              wrong.has_value() ? wrong.value() : ""));
#endif
}

/// Lowering and SSA, which every target shares.
[[nodiscard]] cc::optional<cc::string> lower_to_ssa(emit::impl::plan const& plan, program& p)
{
    auto gap = lower(plan, p);
    if (gap.has_value())
        return gap;
    assert_whole(p, control_flow::structured, "lowering");
    construct_ssa(p);
    assert_whole(p, control_flow::structured, "construct_ssa");
    keep_invariant_positions(p);
    state_constant_tables(p);
    assert_whole(p, control_flow::structured, "state_constant_tables");
    return {};
}
} // namespace

cc::optional<cc::string> sgl::ir::compile_spirv(emit::impl::plan const& plan, program& p, cc::vector<u32>& out)
{
    if (auto gap = lower_to_ssa(plan, p); gap.has_value())
        return gap;
    p.stores_table_rows = plan.compiled_for.device_features.has(check::feature::float3_table_workaround);
    // DXIL's passes, each keeping what a SPIR-V header names: its merge, and a loop's continue target
    simplify(p, control_flow::structured);
    assert_whole(p, control_flow::structured, "simplify");
    load_used_parts(p, lane_reads::one_alone);
    assert_whole(p, control_flow::structured, "load_used_parts");
    regroup_lanes(p);
    assert_whole(p, control_flow::structured, "regroup_lanes");
    simplify(p, control_flow::structured);
    assert_whole(p, control_flow::structured, "simplify after regroup_lanes");
    share_common_values(p);
    assert_whole(p, control_flow::structured, "share_common_values");
    hoist_common_values(p);
    assert_whole(p, control_flow::structured, "hoist_common_values");
    remove_unused(p);
    assert_whole(p, control_flow::structured, "remove_unused");
    flatten_branches(p, control_flow::structured, discard_form::branched);
    assert_whole(p, control_flow::structured, "flatten_branches");
    chain_sums(p);
    assert_whole(p, control_flow::structured, "chain_sums");
    recompute_after_calls(p);
    assert_whole(p, control_flow::structured, "recompute_after_calls");
    remove_unused(p);
    assert_whole(p, control_flow::structured, "remove_unused after recompute_after_calls");
    out = write_spirv(p);
    return {};
}

cc::optional<cc::string> sgl::ir::compile_dxil(emit::impl::plan const& plan, program& p, cc::vector<byte>& out)
{
    if (auto gap = lower_to_ssa(plan, p); gap.has_value())
        return gap;
    // A loop of a subgroup operation keeps its structure, which the writer reads to keep a break's blocks in the loop.
    auto flow = control_flow::unstructured;
    for (auto const& i : p.instructions)
        if (i.code == op::subgroup)
            flow = control_flow::structured;
    simplify(p, flow);
    assert_whole(p, flow, "simplify");
    load_used_parts(p, lane_reads::each);
    assert_whole(p, flow, "load_used_parts");
    share_common_values(p);
    assert_whole(p, flow, "share_common_values");
    hoist_common_values(p);
    assert_whole(p, flow, "hoist_common_values");
    remove_unused(p);
    assert_whole(p, flow, "remove_unused");
    // EMIT-296: a discard a branch alone guards is DXIL's one conditional discard, as DXC writes `clip`, where nothing
    // costly follows it; judged here, since no pass after this one adds or moves an operation across a discard
    auto const loads = plan.compiled_for.device_features.has(check::feature::ray_query_load_workaround)
                         ? load_speculation::nonuniform_after_ray_query
                         : load_speculation::none;
    flatten_branches(p, flow, discard_form::conditional, loads);
    assert_whole(p, flow, "flatten_branches");
    chain_sums(p);
    assert_whole(p, flow, "chain_sums");
    recompute_after_calls(p);
    assert_whole(p, flow, "recompute_after_calls");
    remove_unused(p);
    assert_whole(p, flow, "remove_unused after recompute_after_calls");
    return write_dxil(p, out);
}

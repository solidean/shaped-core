#include "passes.hh"

#include <clean-core/container/vector.hh>
#include <shaped-graphics-language/ir/ir.hh>

using namespace sgl;
using namespace sgl::ir;

void sgl::ir::keep_invariant_positions(program& p)
{
    auto stack = cc::vector<u32>();
    auto seen = cc::vector<bool>::create_filled(p.instructions.size(), false);
    auto const reach = [&](value_ref v)
    {
        if (is_operation(v) && !seen[index_of(v)])
        {
            seen[index_of(v)] = true;
            stack.push_back(index_of(v));
        }
    };
    for (auto const& i : p.instructions)
        if (i.code == op::stage_store && p.stage_elements[p.operands_of(i)[0]].is_invariant)
            reach(value_ref(p.operands_of(i)[1]));
    // everything the position is computed from, through phis too, keeps its order and stays uncontracted
    while (!stack.empty())
    {
        auto& i = p.instructions[stack.back()];
        stack.pop_back();
        if (u8(i.guarantee) < u8(check::float_level::precise))
            i.guarantee = check::float_level::precise;
        auto const operands = p.operands_of(i);
        for (auto k = isize(0); k < operands.size(); ++k)
            if (operand_role(i.code, k) == operand::value)
                reach(value_ref(operands[k]));
    }
}

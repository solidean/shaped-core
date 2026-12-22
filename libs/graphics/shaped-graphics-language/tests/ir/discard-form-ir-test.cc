#include "ir-test-support.hh"

#include <clean-core/string/string.hh>
#include <shaped-graphics-language/ir/passes.hh>
#include <shaped-graphics-language/ir/verify.hh>

using namespace cc::primitive_defines;
using namespace sgl_test::impl;

// EMIT-296: DXIL's flattening writes a discard an `if` alone guards with the `if`'s condition, and no branch, where
// nothing costly may follow it before the entry point ends, and keeps its branch where something may.

namespace
{
void require_whole(program const& p, control_flow flow)
{
    auto const wrong = verify(p, flow);
    CHECK(!wrong.has_value()).dump("first wrong", wrong.value_or(cc::string()));
}

/// The discards of `p`: how many take a condition, and how many stand behind a branch.
struct discard_counts
{
    isize flat = 0;
    isize branched = 0;
};

[[nodiscard]] discard_counts discards_of(program const& p)
{
    auto counts = discard_counts();
    for (auto const& i : p.instructions)
        if (i.code == op::discard)
            ++(i.count == 1 ? counts.flat : counts.branched);
    return counts;
}

/// What follows `if x < 2 => discard` before the entry point ends.
enum class after
{
    nothing,
    /// Arithmetic and the store of its result.
    arithmetic,
    /// A read of a binding's plain member, which is constant data.
    constant,
    /// A read of a buffer's element.
    buffer_read,
    /// A buffer's read on one way of a later branch alone.
    buffer_read_on_one_way,
    /// A loop.
    loop,
};

[[nodiscard]] char const* name_of(after a)
{
    switch (a)
    {
    case after::nothing:
        return "nothing";
    case after::arithmetic:
        return "arithmetic";
    case after::constant:
        return "constant";
    case after::buffer_read:
        return "buffer read";
    case after::buffer_read_on_one_way:
        return "buffer read on one way";
    case after::loop:
        return "loop";
    }
    return "";
}

/// `x` read from a buffer, then `if x < 2 => discard` in b0 and b1, joined in b2, and then what `a` names.
[[nodiscard]] program_builder discard_then(after a)
{
    auto b = program_builder();
    b.blocks(a == after::loop || a == after::buffer_read_on_one_way ? 6 : 3);
    b.open(0);
    b.select_merge(0, 2);
    auto const x = b.add(op::load, b.float_type, {u32(b.out)});
    b.branch_if(b.add(op::flt, b.bool_type, {u32(x), u32(b.two)}), 1, 2);
    b.open(1);
    b.add(op::discard, type_ref::none, {});
    b.branch(2);
    b.open(2);
    switch (a)
    {
    case after::nothing:
        break;
    case after::arithmetic:
        b.keep(b.add(op::fmul, b.float_type, {u32(x), u32(b.two)}));
        break;
    case after::constant:
    {
        auto const constants
            = b.add_type({.kind = type_kind::pointer, .space = storage::uniform, .element = b.float_type});
        auto const block = global_at(u32(b.p.globals.size()));
        b.p.globals.push_back({.type = constants, .kind = global_kind::constants});
        b.keep(b.add(op::fadd, b.float_type, {u32(x), u32(b.add(op::load, b.float_type, {u32(block)}))}));
        break;
    }
    case after::buffer_read:
        b.keep(b.add(op::load, b.float_type, {u32(b.out)}));
        break;
    case after::buffer_read_on_one_way:
    {
        // if x > 1: keep(buffer[0])
        b.select_merge(2, 4);
        b.branch_if(b.add(op::fgt, b.bool_type, {u32(x), u32(b.one)}), 3, 4);
        b.open(3);
        b.keep(b.add(op::load, b.float_type, {u32(b.out)}));
        b.branch(4);
        b.open(4);
        b.branch(5);
        b.open(5);
        break;
    }
    case after::loop:
    {
        // for t = 1; t < x; t += 1, then keep(t)
        b.branch(3);
        b.open(3);
        b.loop_merge(3, 5, 4);
        auto const t = b.add(op::phi, b.float_type, {u32(b.one), 2, 0, 4});
        b.branch_if(b.add(op::flt, b.bool_type, {u32(t), u32(x)}), 4, 5);
        b.open(4);
        auto const more = b.add(op::fadd, b.float_type, {u32(t), u32(b.one)});
        b.branch(3);
        b.open(5);
        b.keep(t);
        b.p.operands[b.p.instructions[index_of(t)].first + 2] = u32(more);
        break;
    }
    }
    b.finish();
    return b;
}
} // namespace

TEST("sgl ir flatten_branches - a discard is flat where only arithmetic, constants and stores follow it, and keeps its "
     "branch where a buffer's read or a loop may (EMIT-296)")
{
    for (auto const a : {after::nothing, after::arithmetic, after::constant, after::buffer_read,
                         after::buffer_read_on_one_way, after::loop})
        for (auto const flow : {control_flow::unstructured, control_flow::structured})
        {
            auto b = discard_then(a);
            require_whole(b.p, control_flow::structured);
            remove_unused(b.p);
            flatten_branches(b.p, flow, discard_form::conditional);
            require_whole(b.p, flow);
            auto const is_flat = a == after::nothing || a == after::arithmetic || a == after::constant;
            auto const counts = discards_of(b.p);
            CHECK(counts.flat == (is_flat ? 1 : 0)).dump("after", name_of(a)).dump("program", dump(b.p));
            CHECK(counts.branched == (is_flat ? 0 : 1)).dump("after", name_of(a)).dump("program", dump(b.p));
            // SPIR-V's demote takes no condition, whatever follows it
            auto spirv = discard_then(a);
            remove_unused(spirv.p);
            flatten_branches(spirv.p, control_flow::structured, discard_form::branched);
            require_whole(spirv.p, control_flow::structured);
            CHECK(discards_of(spirv.p).flat == 0).dump("after", name_of(a));
        }
}

TEST("sgl ir flatten_branches - a discard in a loop keeps its branch, since it meets the loop again (EMIT-296)")
{
    // for t = 1; t < 2; t += 1: if x < 2 => discard
    for (auto const flow : {control_flow::unstructured, control_flow::structured})
    {
        auto b = program_builder();
        b.blocks(7);
        b.open(0);
        auto const x = b.add(op::load, b.float_type, {u32(b.out)});
        b.branch(1);
        b.open(1);
        b.loop_merge(1, 6, 5);
        auto const t = b.add(op::phi, b.float_type, {u32(b.one), 0, 0, 5});
        b.branch_if(b.add(op::flt, b.bool_type, {u32(t), u32(b.two)}), 2, 6);
        b.open(2);
        b.select_merge(2, 4);
        b.branch_if(b.add(op::flt, b.bool_type, {u32(x), u32(b.two)}), 3, 4);
        b.open(3);
        b.add(op::discard, type_ref::none, {});
        b.branch(4);
        b.open(4);
        b.branch(5);
        b.open(5);
        auto const more = b.add(op::fadd, b.float_type, {u32(t), u32(b.one)});
        b.branch(1);
        b.open(6);
        b.keep(t);
        b.finish();
        b.p.operands[b.p.instructions[index_of(t)].first + 2] = u32(more);
        require_whole(b.p, control_flow::structured);
        remove_unused(b.p);
        flatten_branches(b.p, flow, discard_form::conditional);
        require_whole(b.p, flow);
        auto const counts = discards_of(b.p);
        CHECK(counts.flat == 0).dump("program", dump(b.p));
        CHECK(counts.branched == 1).dump("program", dump(b.p));
    }
}

TEST("sgl ir flatten_branches - of two discards, the one a buffer's read follows keeps its branch and the last is flat "
     "(EMIT-296)")
{
    // if x < 2 => discard; keep(buffer[0]); if x > 1 => discard
    auto b = program_builder();
    b.blocks(5);
    b.open(0);
    b.select_merge(0, 2);
    auto const x = b.add(op::load, b.float_type, {u32(b.out)});
    b.branch_if(b.add(op::flt, b.bool_type, {u32(x), u32(b.two)}), 1, 2);
    b.open(1);
    b.add(op::discard, type_ref::none, {});
    b.branch(2);
    b.open(2);
    b.keep(b.add(op::load, b.float_type, {u32(b.out)}));
    b.select_merge(2, 4);
    b.branch_if(b.add(op::fgt, b.bool_type, {u32(x), u32(b.one)}), 3, 4);
    b.open(3);
    b.add(op::discard, type_ref::none, {});
    b.branch(4);
    b.open(4);
    b.keep(x);
    b.finish();
    require_whole(b.p, control_flow::structured);
    remove_unused(b.p);
    flatten_branches(b.p, control_flow::unstructured, discard_form::conditional);
    require_whole(b.p, control_flow::unstructured);
    auto const counts = discards_of(b.p);
    CHECK(counts.flat == 1).dump("program", dump(b.p));
    CHECK(counts.branched == 1).dump("program", dump(b.p));
    // the flat one is the second, which takes `x > 1`
    for (auto const& i : b.p.instructions)
        if (i.code == op::discard && i.count == 1)
        {
            auto const condition = value_ref(b.p.operands_of(i)[0]);
            REQUIRE(is_operation(condition));
            CHECK(b.p.instructions[index_of(condition)].code == op::fgt).dump("program", dump(b.p));
        }
}

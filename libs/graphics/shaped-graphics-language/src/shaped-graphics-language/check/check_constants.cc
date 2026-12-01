#include <clean-core/string/format.hh>
#include <shaped-graphics-language/builtins/registry.hh>
#include <shaped-graphics-language/check/impl/checker.hh>
#include <shaped-graphics-language/interpret/interpret.hh>

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

// Constants (the spec's checking file, CHK-270 and CHK-310 to CHK-312).
//
// WGSL folds an expression of constants when it creates the shader, and refuses one it cannot fold.
// So the check pass folds every constant of the tree an entry point or a test inlines to, by the abstract machine,
// and refuses the same, on every target: an entry point is written for every target or for none (EMIT-13).

namespace
{
enum class judged : u8
{
    unknown,
    /// Not a constant, or one whose value is sound.
    sound,
    /// A constant that was reported, or holds one that was: nothing around it is reported again.
    reported,
};

struct constant_pass
{
    checker& c;
    checked_module const& m;
    flat_entry_point const& e;
    cc::vector<judged> states;

    void report(flat_expr_id id, diagnostic_kind kind, cc::string_view detail)
    {
        auto const& x = e.at(id);
        // a prelude body is no program's to fix, so its constant is the program's call that reached it
        if (c.is_prelude_file(x.from.file))
            for (auto i = isize(x.inlined_through.count) - 1; i >= 0; --i)
            {
                auto const& site = e.call_sites[isize(x.inlined_through.first) + i];
                if (c.is_prelude_file(site.file))
                    continue;
                auto const where = c.span_of(site.file, site.call);
                for (auto const& d : c.out.diagnostics)
                    if (d.what.kind == kind && d.file == site.file && d.what.where == where)
                        return;
                c.report(kind, site.file, where, cc::format("`{}` {}", c.text_of(site.file, where), detail));
                return;
            }
        auto const where
            = ast::is_valid(x.from.expr) ? c.span_of(x.from.file, x.from.expr) : c.span_of(x.from.file, x.from.stmt);
        // once, however many trees inline the function the expression stands in
        for (auto const& d : c.out.diagnostics)
            if (d.what.kind == kind && d.file == x.from.file && d.what.where == where)
                return;
        auto& d = c.report(kind, x.from.file, where, cc::format("`{}` {}", c.text_of(x.from.file, where), detail));
        // a parameter of an inlined function stands for its argument, so the call may be what makes it constant
        if (x.inlined_through.count > 0)
        {
            auto const& site = e.call_sites[isize(x.inlined_through.first) + isize(x.inlined_through.count) - 1];
            d.notes.push_back({.file = site.file,
                               .where = c.span_of(site.file, site.call),
                               .message = "reached through this call, whose arguments stand in for its parameters"});
        }
    }

    /// The value of constant `id`, which judging its operands has found sound.
    [[nodiscard]] outcome value_of(flat_expr_id id) const { return evaluate_constant(m, e, id); }

    judged judge(flat_expr_id id)
    {
        auto& state = states[index_of(id)];
        if (state != judged::unknown)
            return state;
        state = judged::sound;
        state = judge_node(id);
        return state;
    }

    judged judge_all(ast::range_of<flat_expr_id> range)
    {
        auto result = judged::sound;
        for (auto const argument : e.at(range))
            if (judge(argument) == judged::reported)
                result = judged::reported;
        return result;
    }

    judged judge_node(flat_expr_id id)
    {
        auto const& x = e.at(id);
        if (auto const* const construct = x.node.try_as<flat_construct>())
            return judge_all(construct->arguments);
        if (auto const* const member = x.node.try_as<flat_member>())
            return judge(member->object);
        if (auto const* const n = x.node.try_as<flat_not>())
            return judge(n->operand);
        if (auto const* const a = x.node.try_as<flat_and>())
            return judge(a->lhs) == judged::reported || judge(a->rhs) == judged::reported ? judged::reported
                                                                                          : judged::sound;
        if (auto const* const o = x.node.try_as<flat_or>())
            return judge(o->lhs) == judged::reported || judge(o->rhs) == judged::reported ? judged::reported
                                                                                          : judged::sound;
        if (auto const* const call = x.node.try_as<flat_call>())
            return judge_call(id, *call);
        if (auto const* const element = x.node.try_as<flat_element>())
            return judge_element(*element);
        return judged::sound;
    }

    /// CHK-309: an index that folds to a constant names one element, whatever expression spelled it.
    /// WGSL refuses one past the end at shader creation, so every target refuses it alike.
    judged judge_element(flat_element const& element)
    {
        if (judge(element.object) == judged::reported || judge(element.index) == judged::reported)
            return judged::reported;
        auto const array = e.at(element.object).type;
        if (!is_valid(array) || array == checked_module::error_type || m.at(array).kind != type_kind::array
            || m.at(array).count <= 0 || !is_constant(m, e, element.index))
            return judged::sound;
        auto const folded = value_of(element.index);
        if (folded.status != run_status::ok || folded.result.leaves.size() != 1)
            return judged::sound;
        auto const& leaf = folded.result.leaves[0];
        auto const at = leaf.kind == value_kind::scalar_uint ? i64(leaf.as_uint()) : i64(leaf.as_int());
        if (at >= 0 && at < m.at(array).count)
            return judged::sound;
        report(element.index, diagnostic_kind::invalid_constant_argument,
               cc::format("is {}, which is no index into {}, whose elements are 0 ..< {}", at, m.name_of(array),
                          m.at(array).count));
        return judged::reported;
    }

    judged judge_call(flat_expr_id id, flat_call const& call)
    {
        if (judge_all(call.arguments) == judged::reported)
            return judged::reported;
        auto const* const record = m.builtin_function(call.intrinsic);
        auto const arguments = e.at(call.arguments);
        if (record == nullptr || arguments.empty())
            return judged::sound;

        // CHK-270 and CHK-311: WGSL judges a shift's count and an integer divisor alone, whatever their left side is
        auto const last = arguments[arguments.size() - 1];
        if (record->judged_last != builtins::judged_operand::none && is_constant(m, e, last))
        {
            auto const operand = value_of(last);
            if (operand.status != run_status::ok)
                return judged::sound;
            for (auto const& leaf : operand.result.leaves)
            {
                // a 64-bit operand counts to 63 (CHK-452)
                auto const width = is_64_bit(leaf.kind) ? 64u : 32u;
                if (record->judged_last == builtins::judged_operand::shift_count && leaf.wide_bits() >= width)
                {
                    report(id, diagnostic_kind::shift_out_of_range,
                           cc::format("shifts by {}, which moves every bit out of {}; a constant count is 0 to {}",
                                      leaf.kind == value_kind::scalar_int    ? i64(leaf.as_int())
                                      : leaf.kind == value_kind::scalar_long ? leaf.as_long()
                                                                             : i64(leaf.wide_bits()),
                                      width, width - 1));
                    return judged::reported;
                }
                if (record->judged_last == builtins::judged_operand::divisor && leaf.wide_bits() == 0)
                {
                    report(id, diagnostic_kind::constant_without_value,
                           "divides an integer by a constant zero, which no target gives a value");
                    return judged::reported;
                }
            }
        }

        if (!is_constant(m, e, id))
            return judged::sound;

        // CHK-311: a call of constants that EVAL leaves without a value is wrong on every run
        auto const folded = value_of(id);
        if (folded.status == run_status::program_error)
        {
            report(id, diagnostic_kind::constant_without_value, cc::format("has no value: {}", folded.detail));
            return judged::reported;
        }
        if (folded.status != run_status::ok)
            return judged::sound;

        // CHK-312: what WGSL folds exactly and cannot hold, and the same of a short and a long, which WGSL has not
        if (record->unrepresentable_when_constant != nullptr)
        {
            auto in = cc::vector<scalar>();
            auto is_wgsls = true;
            for (auto const argument : arguments)
                for (auto const& leaf : value_of(argument).result.leaves)
                {
                    in.push_back(leaf.widened());
                    if (is_16_bit(leaf.kind) || is_64_bit(leaf.kind))
                        is_wgsls = false;
                }
            if (auto const why = record->unrepresentable_when_constant(in); !why.empty())
            {
                // a conversion's constant keeps its value or is refused; only one at run time keeps the low bits
                auto const is_conversion = why.starts_with("an integer converted to");
                report(id, diagnostic_kind::constant_not_representable,
                       is_conversion ? cc::format("is {}, whose value a constant keeps; the low bits are a run-time "
                                                  "conversion's, or a mask's (CHK-197)",
                                                  why)
                       : is_wgsls ? cc::format("is {}, which WGSL refuses in a constant", why)
                                  : cc::format("is {}, which has no value (EVAL-150), so no constant holds it", why));
                return judged::reported;
            }
        }
        // CHK-563: a named NaN or infinity among the operands says the non-finite result is meant
        auto const is_non_finite = [](scalar const& widened)
        {
            if (widened.kind == value_kind::scalar_double)
                return ((u64(widened.high) << 32) | widened.bits) << 1 >= u64(0xffe0'0000'0000'0000);
            return widened.kind == value_kind::scalar_float && !(widened.as_float() - widened.as_float() == 0.0f);
        };
        for (auto const argument : arguments)
            for (auto const& leaf : value_of(argument).result.leaves)
                if (is_non_finite(leaf.widened()))
                    return judged::sound;
        // a half past its range is infinite as well, which WGSL refuses alike
        for (auto const& folded_leaf : folded.result.leaves)
            if (auto const leaf = folded_leaf.widened();
                leaf.kind == value_kind::scalar_float && !(leaf.as_float() - leaf.as_float() == 0.0f))
            {
                report(id, diagnostic_kind::constant_not_representable,
                       leaf.as_float() == leaf.as_float() ? "is an infinite float, which WGSL refuses in a constant"
                                                          : "is a NaN, which WGSL refuses in a constant");
                return judged::reported;
            }
        return judged::sound;
    }
};
} // namespace

void checker::judge_constants(flat_entry_point const& structured)
{
    auto pass = constant_pass{.c = *this,
                              .m = out,
                              .e = structured,
                              .states = cc::vector<judged>::create_filled(structured.exprs.size(), judged::unknown)};
    for (auto i = isize(0); i < structured.exprs.size(); ++i)
        (void)pass.judge(flat_expr_id(i32(i)));
}

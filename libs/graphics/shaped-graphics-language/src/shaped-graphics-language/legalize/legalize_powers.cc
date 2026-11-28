#include <shaped-graphics-language/builtins/impl/soft_math.hh>
#include <shaped-graphics-language/builtins/registry.hh>
#include <shaped-graphics-language/legalize/impl/legalizer.hh>
#include <shaped-graphics-language/legalize/impl/walk.hh>

// LEGAL-74, right after G1: a `pow` whose exponent is a constant integer 0 to 256 is a chain of multiplications
// (EMIT-294), so every target and both native routes write the same operations.

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

namespace
{
/// A `pow` of the tree and the `n` of its exponent.
struct power
{
    flat_expr_id call = flat_expr_id::none;
    i32 n = -1;
};

/// The calls of `pow` with such an exponent that the body reaches once, found before anything is rewritten.
struct power_finder
{
    checked_module const& m;
    flat_entry_point const& e;
    /// How often the walk reached each expression: one reached twice is shared, and stays as it is.
    cc::vector<u8> reached;
    /// Per local: the value of the immutable `let` that declares it, which a constant exponent reads through.
    cc::vector<flat_expr_id> let_of;
    cc::vector<flat_expr_id> calls;

    [[nodiscard]] bool is_pow(flat_call const& call) const
    {
        auto const* const record = m.builtin_function(call.intrinsic);
        return record != nullptr && record->name == "pow" && is_known(e, call.arguments) && call.arguments.count == 2;
    }

    void expr(flat_expr_id id, int depth)
    {
        if (!is_known(e, id) || depth > k_max_depth)
            return;
        auto& count = reached[index_of(id)];
        if (count < 2)
            ++count;
        auto const& x = e.at(id);
        if (auto const* const call = x.node.try_as<flat_call>(); call != nullptr && count == 1 && is_pow(*call))
            calls.push_back(id);
        if (auto const* const b = x.node.try_as<flat_block>())
            body(b->body, depth + 1);
        for_each_operand(e, x, [&](flat_expr_id operand) { expr(operand, depth + 1); });
    }

    void body(ast::range_of<flat_stmt_id> range, int depth)
    {
        if (!is_known(e, range) || depth > k_max_depth)
            return;
        for (auto const id : e.at(range))
            stmt(id, depth);
    }

    void stmt(flat_stmt_id id, int depth)
    {
        if (!is_known(e, id))
            return;
        auto const& s = e.at(id);
        if (auto const* const let = s.node.try_as<flat_let>();
            let != nullptr && is_known(e, let->local) && !e.at(let->local).is_mut)
            let_of[index_of(let->local)] = let->value;
        for_each_expr_of(e, s, [&](flat_expr_id x) { expr(x, depth + 1); });
        for_each_pattern_of(e, s,
                            [&](ast::range_of<flat_expr_id> patterns)
                            {
                                if (is_known(e, patterns))
                                    for (auto const p : e.at(patterns))
                                        expr(p, depth + 1);
                            });
        for_each_body_of(e, s, [&](ast::range_of<flat_stmt_id> inner) { body(inner, depth + 1); });
    }

    /// The leaves of `id` where it is constant, reading through immutable lets and pure builtins; false elsewhere.
    [[nodiscard]] bool leaves_of(flat_expr_id id, int depth, cc::vector<scalar>& into) const
    {
        if (!is_known(e, id) || depth > k_max_depth)
            return false;
        auto const& x = e.at(id);
        if (auto const* const f = x.node.try_as<flat_literal>())
        {
            into.push_back(scalar::of(f32(f->value)));
            return true;
        }
        if (auto const* const n = x.node.try_as<flat_int_literal>())
        {
            into.push_back(n->is_unsigned ? scalar::of_uint(u32(n->value)) : scalar::of(n->value));
            return true;
        }
        if (auto const* const ref = x.node.try_as<flat_local_ref>())
            return is_known(e, ref->local) && leaves_of(let_of[index_of(ref->local)], depth + 1, into);
        if (auto const* const construct = x.node.try_as<flat_construct>())
        {
            if (!is_known(e, construct->arguments))
                return false;
            for (auto const a : e.at(construct->arguments))
                if (!leaves_of(a, depth + 1, into))
                    return false;
            return true;
        }
        auto const* const call = x.node.try_as<flat_call>();
        if (call == nullptr || !call->is_pure || !is_known(e, call->arguments))
            return false;
        auto const* const record = m.builtin_function(call->intrinsic);
        if (record == nullptr || record->evaluate == nullptr || record->uses_derivatives || record->is_subgroup_operation
            || record->is_quad_operation || record->is_barrier || record->is_atomic || record->differs_between_invocations
            || record->bytes_words > 0 || record->mark != builtins::index_mark::none)
            return false;
        auto arguments = cc::vector<scalar>();
        for (auto const a : e.at(call->arguments))
            if (!leaves_of(a, depth + 1, arguments))
                return false;
        if (arguments.empty() || (record->undefined_when != nullptr && !record->undefined_when(arguments).empty()))
            return false;
        auto result = cc::vector<scalar>();
        record->evaluate(arguments, result);
        if (result.empty())
            return false;
        into.push_back_range(result);
        return true;
    }

    /// The `n` every lane of `pow`'s exponent is, where each is the same integer 0 to 256; -1 elsewhere.
    [[nodiscard]] i32 exponent_of(flat_call const& call) const
    {
        auto lanes = cc::vector<scalar>();
        if (!leaves_of(e.at(call.arguments)[1], 0, lanes) || lanes.empty())
            return -1;
        auto n = -1;
        for (auto const& lane : lanes)
        {
            auto const wide = lane.widened();
            auto const value = wide.kind == value_kind::scalar_float ? f64(wide.as_float())
                             : wide.kind == value_kind::scalar_int   ? f64(wide.as_int())
                             : wide.kind == value_kind::scalar_uint  ? f64(wide.as_uint())
                                                                     : -1.0;
            auto const k = builtins::impl::multiplied_exponent(value);
            if (k < 0 || (n >= 0 && k != n))
                return -1;
            n = k;
        }
        return n;
    }

    [[nodiscard]] cc::vector<power> find(cc::span<flat_stmt_id const> top)
    {
        reached.clear_resize_to_filled(e.exprs.size(), u8(0));
        let_of.clear_resize_to_filled(e.locals.size(), flat_expr_id::none);
        for (auto const id : top)
            stmt(id, 0);
        auto result = cc::vector<power>();
        for (auto const id : calls)
            if (reached[index_of(id)] == 1)
                if (auto const n = exponent_of(e.at(id).node.as<flat_call>()); n >= 0)
                    result.push_back({.call = id, .n = n});
        return result;
    }
};

/// The `*` of two values of `type`; none where the prelude has none.
[[nodiscard]] symbol_id multiply_of(checked_module const& m, type_id type)
{
    for (auto i = isize(0); i < m.symbols.size(); ++i)
    {
        auto const& s = m.symbols[i];
        if (s.kind != symbol_kind::function || !is_valid(s.intrinsic) || s.info < 0 || s.operator_spelling != "*")
            continue;
        auto const& f = m.functions[s.info];
        auto const parameters = m.at(f.parameters);
        if (f.result == type && parameters.size() == 2 && parameters[0].type == type && parameters[1].type == type)
            return symbol_id(i);
    }
    return symbol_id::none;
}

/// 1 of `type`, a float or a half or a vector of either.
[[nodiscard]] flat_expr_id one_of(flat_builder& out, type_id type)
{
    auto const scalar_one = [&](type_id t)
    {
        auto lane = out.literal(1.0);
        if (out.m.name_of(t) != builtins::k_float)
            lane = out.call(out.m.name_of(t), cc::span<flat_expr_id const>(&lane, 1));
        return lane;
    };
    auto const& t = out.m.at(type);
    if (t.kind != type_kind::structure || !t.has_swizzles)
        return scalar_one(type);
    auto lanes = cc::vector<flat_expr_id>();
    for (auto const& member : out.m.at(t.members))
        lanes.push_back(scalar_one(member.type));
    return out.construct(type, lanes);
}

/// Whether `id` reads the same value wherever it is read again: a float literal, an immutable local, a member of one.
[[nodiscard]] bool is_stable(flat_entry_point const& e, flat_expr_id id, int depth)
{
    if (!is_known(e, id) || depth > k_max_depth)
        return false;
    auto const& node = e.at(id).node;
    if (node.is<flat_literal>())
        return true;
    if (auto const* const ref = node.try_as<flat_local_ref>())
        return is_known(e, ref->local) && !e.at(ref->local).is_mut;
    if (auto const* const member = node.try_as<flat_member>())
        return is_stable(e, member->object, depth + 1);
    return false;
}

/// A fresh copy of the stable `id`, since every expression of a tree has one parent.
[[nodiscard]] flat_expr_id copied(flat_builder& out, flat_expr_id id, int depth)
{
    auto x = out.e.at(id);
    if (auto* const member = x.node.try_as<flat_member>())
        member->object = copied(out, member->object, depth + 1);
    out.e.exprs.push_back(cc::move(x));
    return flat_expr_id(out.e.exprs.size() - 1);
}

/// `p.call` as a block that binds its base and leaves with the chain of `multiplied_power`.
void lower_power(flat_builder& out, power const& p)
{
    auto const x = out.e.at(p.call);
    auto const& call = x.node.as<flat_call>();
    auto const base = out.e.at(call.arguments)[0];
    auto const multiply = multiply_of(out.m, x.type);
    if (!is_valid(multiply) && p.n > 1)
        return;
    out.from = x.from;
    out.inlined_through = x.inlined_through;
    auto const label = out.add_label("power");
    auto stmts = stmt_list();
    auto const bound = [&](cc::string_view name, flat_expr_id value)
    {
        auto const local = out.add_local(local_kind::temporary, name, x.type);
        stmts.push_back(out.let(local, value));
        return local;
    };
    // a stable base is read where it stands, at each use; anything else is evaluated once, its effect included
    auto const stable = is_stable(out.e, base, 0);
    auto const base_local = stable ? local_id::none : bound("base", base);
    auto const base_read = [&] { return stable ? copied(out, base, 0) : out.local(base_local); };
    auto const product = [&](flat_expr_id a, flat_expr_id b)
    {
        flat_expr_id const operands[] = {a, b};
        auto const args = out.expr_list(operands);
        return out.add_expr(
            x.type,
            flat_call{.callee = multiply, .intrinsic = out.m.at(multiply).intrinsic, .is_pure = true, .arguments = args});
    };

    auto value = flat_expr_id::none;
    if (p.n == 0)
        value = one_of(out, x.type);
    else
    {
        auto top = 0;
        while ((p.n >> (top + 1)) != 0)
            ++top;
        // the chain `multiplied_power` computes, so the interpreter meets the bits every target does
        auto r = base_read();
        for (auto bit = top - 1; bit >= 0; --bit)
        {
            if (is_stable(out.e, r, 0))
                r = product(r, copied(out, r, 0));
            else
            {
                auto const power = bound("power", r);
                r = product(out.local(power), out.local(power));
            }
            if (((p.n >> bit) & 1) != 0)
                r = product(r, base_read());
        }
        value = r;
    }
    stmts.push_back(out.leave(label, value));
    auto const block = out.block_expr(label, x.type, stmts);
    out.e.exprs[index_of(p.call)].node = out.e.at(block).node;
}
} // namespace

bool sgl::check::impl::has_constant_powers(checked_module const& m, flat_entry_point const& e)
{
    if (!is_known(e, e.body))
        return false;
    auto finder = power_finder{.m = m, .e = e};
    return !finder.find(e.at(e.body)).empty();
}

stmt_list sgl::check::impl::lower_constant_powers(flat_builder& out, stmt_list const& body)
{
    auto finder = power_finder{.m = out.m, .e = out.e};
    auto const found = finder.find(body);
    for (auto const& p : found)
        lower_power(out, p);
    return body;
}

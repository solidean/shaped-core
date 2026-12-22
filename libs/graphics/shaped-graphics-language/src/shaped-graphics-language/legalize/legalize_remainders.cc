#include <shaped-graphics-language/builtins/registry.hh>
#include <shaped-graphics-language/legalize/impl/legalizer.hh>
#include <shaped-graphics-language/legalize/impl/walk.hh>

// LEGAL-75, right after LEGAL-74: a float `%` is written out in the form its float guarantee takes (EMIT-309).
// So every target and both native routes compute the same operations, and none takes its own `%`, `fmod` or `frem`.

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

namespace
{
/// Whether `call` is a `%` of floats or halves, a scalar beside a vector included.
[[nodiscard]] bool is_float_remainder(checked_module const& m, flat_entry_point const& e, flat_call const& call)
{
    auto const* const record = m.builtin_function(call.intrinsic);
    if (record == nullptr || !record->name.starts_with("remainder") || !is_known(e, call.arguments)
        || call.arguments.count != 2 || !is_valid(record->result))
        return false;
    auto const kind = m.builtins->at(record->result).leaf_kind;
    return kind == value_kind::scalar_float || kind == value_kind::scalar_half;
}

/// The float `%` calls the body reaches once, found before anything is rewritten.
struct remainder_finder
{
    checked_module const& m;
    flat_entry_point const& e;
    /// How often the walk reached each expression: one reached twice is shared, and stays as it is.
    cc::vector<u8> reached;
    cc::vector<flat_expr_id> calls;

    void expr(flat_expr_id id, int depth)
    {
        if (!is_known(e, id) || depth > k_max_depth)
            return;
        auto& count = reached[index_of(id)];
        if (count < 2)
            ++count;
        auto const& x = e.at(id);
        if (auto const* const call = x.node.try_as<flat_call>();
            call != nullptr && count == 1 && is_float_remainder(m, e, *call))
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

    [[nodiscard]] cc::vector<flat_expr_id> find(cc::span<flat_stmt_id const> top)
    {
        reached.clear_resize_to_filled(e.exprs.size(), u8(0));
        for (auto const id : top)
            stmt(id, 0);
        auto result = cc::vector<flat_expr_id>();
        for (auto const id : calls)
            if (reached[index_of(id)] == 1)
                result.push_back(id);
        return result;
    }
};

/// Writes one `%` out as the statements of its block, a lane at a time, each lane as a float.
struct remainder_writer
{
    flat_builder& out;
    float_level level;
    stmt_list& stmts;

    type_id uint_type = out.type_named(builtins::k_uint);

    // ---- expressions

    [[nodiscard]] flat_expr_id call(cc::string_view name, flat_expr_id a)
    {
        return out.call(name, cc::span<flat_expr_id const>(&a, 1));
    }
    [[nodiscard]] flat_expr_id call(cc::string_view name, flat_expr_id a, flat_expr_id b)
    {
        flat_expr_id const operands[] = {a, b};
        return out.call(name, operands);
    }
    [[nodiscard]] flat_expr_id select(flat_expr_id condition, flat_expr_id if_true, flat_expr_id if_false)
    {
        flat_expr_id const operands[] = {condition, if_true, if_false};
        return out.call("select", operands);
    }
    [[nodiscard]] flat_expr_id number(f64 value) { return out.literal(value); }
    [[nodiscard]] flat_expr_id bits(u32 value)
    {
        return out.add_expr(uint_type, flat_int_literal{.value = i32(value), .is_unsigned = true, .is_hex = true});
    }
    [[nodiscard]] flat_expr_id whole(i32 value) { return out.int_literal(value); }

    /// A `let` of `value`, read wherever it is used again.
    [[nodiscard]] local_id bound(cc::string_view name, flat_expr_id value)
    {
        auto const local = out.add_local(local_kind::temporary, name, out.e.at(value).type);
        stmts.push_back(out.let(local, value));
        return local;
    }
    [[nodiscard]] local_id variable(cc::string_view name, flat_expr_id value)
    {
        auto const local = add_temporary_var(out, name, out.e.at(value).type);
        stmts.push_back(out.var(local, value));
        return local;
    }
    [[nodiscard]] flat_expr_id read(local_id local) { return out.local(local); }
    /// The immutable local `value` reads, or a `let` of it.
    [[nodiscard]] local_id reused(cc::string_view name, flat_expr_id value)
    {
        if (auto const* const ref = out.e.at(value).node.try_as<flat_local_ref>();
            ref != nullptr && is_known(out.e, ref->local) && !out.e.at(ref->local).is_mut)
            return ref->local;
        return bound(name, value);
    }

    // ---- the forms

    /// EMIT-309's textbook form: `a - b * trunc(a / b)`, each step rounded as the guarantee lets the target round it.
    [[nodiscard]] flat_expr_id textbook(local_id a, local_id b)
    {
        auto const q = call("trunc", call("divide", read(a), read(b)));
        return call("subtract", read(a), call("multiply", read(b), q));
    }

    /// `.specials`: the textbook form, a zero taking `a`'s sign and an infinite `b` beside a finite `a` giving `a`.
    [[nodiscard]] flat_expr_id with_specials(local_id a, local_id b)
    {
        auto const r = bound("r", textbook(a, b));
        // `a * 0.0` is a zero of `a`'s sign wherever `a` is finite; an infinite `a` made `r` a NaN already
        auto const signed_zero
            = select(call("equal", read(r), number(0.0)), call("multiply", read(a), number(0.0)), read(r));
        auto const only_b_infinite = out.and_(call("is_inf", read(b)), out.not_(call("is_inf", read(a))));
        return select(only_b_infinite, read(a), signed_zero);
    }

    /// `x - q * y`, with `q * y` the exact sum `hi + lo` of Dekker's product.
    /// `q` is split here and `y` was split as `yh + yl`; it is exact wherever `x - q * y` is a float and `q` an
    /// integer below 2^24.
    [[nodiscard]] flat_expr_id dekker(local_id x, local_id q, local_id y, local_id yh, local_id yl)
    {
        auto const hi = bound("hi", call("multiply", read(q), read(y)));
        auto const tq = bound("tq", call("multiply", number(4097.0), read(q)));
        auto const qh = bound("qh", call("subtract", read(tq), call("subtract", read(tq), read(q))));
        auto const ql = bound("ql", call("subtract", read(q), read(qh)));
        auto lo = call("subtract", call("multiply", read(qh), read(yh)), read(hi));
        lo = call("add", lo, call("multiply", read(qh), read(yl)));
        lo = call("add", lo, call("multiply", read(ql), read(yh)));
        lo = call("add", lo, call("multiply", read(ql), read(yl)));
        auto const low = bound("lo", lo);
        return call("subtract", call("subtract", read(x), read(hi)), read(low));
    }

    /// `|a| % |b|` by the truncated quotient, corrected by one where the remainder of it is outside `[0, |b|)`.
    /// It is exact where `|b|` is at most 2^64, `|a / b|` below 2^22 and no partial product is a denormal.
    /// A 2.5-ULP division truncates to a quotient at most one away there, which one correction mends.
    [[nodiscard]] flat_expr_id corrected_magnitude(local_id x, local_id y)
    {
        auto const ty = bound("ty", call("multiply", number(4097.0), read(y)));
        auto const yh = bound("yh", call("subtract", read(ty), call("subtract", read(ty), read(y))));
        auto const yl = bound("yl", call("subtract", read(y), read(yh)));
        auto const q0 = bound("q", call("trunc", call("divide", read(x), read(y))));
        auto const r0 = bound("r", dekker(x, q0, y, yh, yl));
        // a quotient one too large leaves a remainder in (-|b|, 0), which is a float; one too small may not be
        auto const step = select(call("less", read(r0), number(0.0)), number(-1.0),
                                 select(call("greater_equal", read(r0), read(y)), number(1.0), number(0.0)));
        auto const q = bound("q", call("add", read(q0), step));
        return dekker(x, q, y, yh, yl);
    }

    /// `magnitude` with `a`'s sign bit, a zero's too.
    [[nodiscard]] flat_expr_id signed_like(flat_expr_id magnitude, local_id a)
    {
        auto const sign = call("bit_and_uint", call("reinterpret_as_uint", read(a)), bits(0x8000'0000u));
        return call("reinterpret_as_float", call("bit_or_uint", call("reinterpret_as_uint", magnitude), sign));
    }

    /// `x % y` of magnitudes by the corrected quotient, and `x` itself where it is below `y`.
    /// Both are scaled down by 2^64 where `y` is past it, so `4097 * y` and `q * y` stay finite.
    /// That is exact, since `x` is then at least `y`, and the remainder below `y` scales back exactly.
    [[nodiscard]] flat_expr_id scaled_magnitude(local_id x, local_id y)
    {
        auto const is_large = bound("large", call("greater", read(y), number(0x1p64)));
        auto const xs = bound("xs", call("multiply", read(x), select(read(is_large), number(0x1p-64), number(1.0))));
        auto const ys = bound("ys", call("multiply", read(y), select(read(is_large), number(0x1p-64), number(1.0))));
        auto const r = call("multiply", corrected_magnitude(xs, ys), select(read(is_large), number(0x1p64), number(1.0)));
        return select(call("less", read(x), read(y)), read(x), r);
    }

    /// `.precise`: the corrected quotient, exact where `|a / b|` is below 2^22, with the special values kept.
    /// An infinite `b` beside a finite `a` is `|a|` below `|b|`, so it gives `a`; a NaN fails the test and stays.
    [[nodiscard]] flat_expr_id corrected(local_id a, local_id b)
    {
        auto const x = bound("x", call("abs", read(a)));
        auto const y = bound("y", call("abs", read(b)));
        return signed_like(scaled_magnitude(x, y), a);
    }

    /// `.ieee`: exact for every pair, denormals included.
    /// It is the corrected quotient where that holds, and a long division of the mantissas everywhere else.
    [[nodiscard]] flat_expr_id exact(local_id a, local_id b)
    {
        auto const result = variable("remainder", number(0.0));
        auto const ua = bound("ua", call("bit_and_uint", call("reinterpret_as_uint", read(a)), bits(0x7fff'ffffu)));
        auto const ub = bound("ub", call("bit_and_uint", call("reinterpret_as_uint", read(b)), bits(0x7fff'ffffu)));
        auto const sign = bound("sign", call("bit_and_uint", call("reinterpret_as_uint", read(a)), bits(0x8000'0000u)));
        auto const set = [&](stmt_list& into, flat_expr_id value) { into.push_back(out.assign(read(result), value)); };

        // NaN of a zero divisor, an infinite or NaN dividend and a NaN divisor; `a` itself where `|a| < |b|`
        auto const is_nan = out.or_(call("equal_uint", read(ub), bits(0)),
                                    out.or_(call("greater_equal_uint", read(ua), bits(0x7f80'0000u)),
                                            call("greater_uint", read(ub), bits(0x7f80'0000u))));
        auto nan_body = stmt_list();
        set(nan_body, call("reinterpret_as_float", bits(0x7fc0'0000u)));
        auto smaller_body = stmt_list();
        set(smaller_body, read(a));

        // the corrected quotient where `|b| >= 2^-102`, so no partial product is a denormal, and `|a / b| < 2^22`
        auto const corrects = out.and_(call("greater_equal_uint", read(ub), bits(0x0c80'0000u)),
                                       call("less_uint", read(ua), call("add_uint", read(ub), bits(0x0b00'0000u))));
        auto corrected_body = stmt_list();
        {
            auto const outer = cc::move(stmts);
            stmts = {};
            auto const x = bound("x", call("reinterpret_as_float", read(ua)));
            auto const y = bound("y", call("reinterpret_as_float", read(ub)));
            set(stmts, signed_like(scaled_magnitude(x, y), a));
            corrected_body = cc::move(stmts);
            stmts = cc::move(outer);
        }

        // the long division: each operand a whole mantissa times 2 to its exponent
        // a denormal's mantissa has no implicit bit, and its exponent is the least one
        auto divided_body = stmt_list();
        {
            auto const outer = cc::move(stmts);
            stmts = {};
            auto const field_a = bound("ea", call("int", call("shift_right_uint", read(ua), bits(23))));
            auto const field_b = bound("eb", call("int", call("shift_right_uint", read(ub), bits(23))));
            auto const is_denormal_a = call("equal_int", read(field_a), whole(0));
            auto const is_denormal_b = call("equal_int", read(field_b), whole(0));
            auto const ea = bound("ea", call("max", read(field_a), whole(1)));
            auto const eb = bound("eb", call("max", read(field_b), whole(1)));
            auto const fraction_a = call("bit_and_uint", read(ua), bits(0x7f'ffffu));
            auto const fraction_b = call("bit_and_uint", read(ub), bits(0x7f'ffffu));
            auto const ma = bound(
                "ma", select(is_denormal_a, fraction_a,
                             call("bit_or_uint", call("bit_and_uint", read(ua), bits(0x7f'ffffu)), bits(0x80'0000u))));
            auto const mb = bound(
                "mb", select(is_denormal_b, fraction_b,
                             call("bit_or_uint", call("bit_and_uint", read(ub), bits(0x7f'ffffu)), bits(0x80'0000u))));
            auto const m = variable("m", call("remainder_uint", read(ma), read(mb)));
            auto const d = variable("d", call("subtract_int", read(ea), read(eb)));
            // each step shifts at most 8 bits into a mantissa below 2^24, so it stays within 32
            auto step = stmt_list();
            {
                auto const outer_step = cc::move(stmts);
                stmts = {};
                auto const s = bound("s", call("min", read(d), whole(8)));
                stmts.push_back(out.assign(
                    read(m), call("remainder_uint", call("shift_left_uint", read(m), call("uint", read(s))), read(mb))));
                stmts.push_back(out.assign(read(d), call("subtract_int", read(d), read(s))));
                step = cc::move(stmts);
                stmts = cc::move(outer_step);
            }
            auto const goes_on
                = out.and_(call("greater_int", read(d), whole(0)), call("not_equal_uint", read(m), bits(0)));
            stmts.push_back(out.while_(out.add_label("divide"), goes_on, step));

            // m times 2^(eb - 150), normalized where that is a normal float
            // below, a denormal holds it exactly, as a multiple of b's least bit; a zero keeps a's sign
            // `m | 1` and `max(e, 1)` keep each conversion defined in the arm a select discards
            auto const top = bound("top", call("int", call("first_bit_high", call("bit_or_uint", read(m), bits(1)))));
            auto const shift = bound("shift", call("subtract_int", whole(23), read(top)));
            auto const e = bound("e", call("subtract_int", read(eb), read(shift)));
            auto const normal = call(
                "bit_or_uint", call("shift_left_uint", call("uint", call("max", read(e), whole(1))), bits(23)),
                call("bit_and_uint", call("shift_left_uint", read(m), call("uint", read(shift))), bits(0x7f'ffffu)));
            auto const denormal
                = call("shift_left_uint", read(m), call("uint", call("subtract_int", read(eb), whole(1))));
            auto const magnitude = select(call("equal_uint", read(m), bits(0)), bits(0),
                                          select(call("greater_equal_int", read(e), whole(1)), normal, denormal));
            set(stmts, call("reinterpret_as_float", call("bit_or_uint", magnitude, read(sign))));
            divided_body = cc::move(stmts);
            stmts = cc::move(outer);
        }

        auto const by_division = out.if_(corrects, corrected_body, divided_body);
        auto const by_size = out.if_(call("less_uint", read(ua), read(ub)), smaller_body,
                                     cc::span<flat_stmt_id const>(&by_division, 1));
        stmts.push_back(out.if_(is_nan, nan_body, cc::span<flat_stmt_id const>(&by_size, 1)));
        return read(result);
    }

    /// One lane of `a % b`, both floats.
    [[nodiscard]] flat_expr_id lane(flat_expr_id a_value, flat_expr_id b_value)
    {
        auto const a = reused("a", a_value);
        auto const b = reused("b", b_value);
        switch (level)
        {
        case float_level::fast:
            return textbook(a, b);
        case float_level::specials:
            return with_specials(a, b);
        case float_level::precise:
            return corrected(a, b);
        case float_level::ieee:
            return exact(a, b);
        }
        return textbook(a, b);
    }
};

/// The number of lanes of `type`, 1 for a scalar.
[[nodiscard]] isize lanes_of(checked_module const& m, type_id type)
{
    auto const& t = m.at(type);
    return t.kind == type_kind::structure && t.has_swizzles ? m.at(t.members).size() : 1;
}

/// `call` as a block that binds its operands and leaves with the form EMIT-309 gives its float guarantee.
/// It is computed lane by lane, a half as a float rounded once.
void lower_remainder(flat_builder& out, flat_expr_id id)
{
    auto const x = out.e.at(id);
    auto const& c = x.node.as<flat_call>();
    auto const operands = out.e.at(c.arguments);
    auto const a = operands[0];
    auto const b = operands[1];
    // CHK-435: the operation's own scope, the functions it was inlined through, not the entry point's strictest
    auto const level = float_level_at(out.m, out.e, x.inlined_through);
    out.from = x.from;
    out.inlined_through = x.inlined_through;
    auto const label = out.add_label("remainder");
    auto stmts = stmt_list();
    auto w = remainder_writer{.out = out, .level = level, .stmts = stmts};

    auto const a_type = out.e.at(a).type;
    auto const b_type = out.e.at(b).type;
    auto const a_local = w.bound("a", a);
    auto const b_local = w.bound("b", b);
    auto const lanes = lanes_of(out.m, x.type);
    auto const is_half = [&](type_id t)
    {
        auto const& info = out.m.at(t);
        auto const scalar = info.kind == type_kind::structure && info.has_swizzles ? out.m.at(info.members)[0].type : t;
        return out.m.name_of(scalar) == "half";
    };
    auto const lane_of = [&](local_id local, type_id type, isize i)
    {
        auto v = lanes_of(out.m, type) == 1 ? w.read(local) : out.member(w.read(local), i32(i));
        return is_half(type) ? w.call("float", v) : v;
    };
    auto results = cc::vector<flat_expr_id>();
    for (auto i = isize(0); i < lanes; ++i)
    {
        auto r = w.lane(lane_of(a_local, a_type, i), lane_of(b_local, b_type, i));
        if (is_half(x.type))
            r = w.call("half", r);
        // a lane's result is bound, so the next lane's statements come after it
        results.push_back(lanes == 1 ? r : w.read(w.bound("lane", r)));
    }
    auto const value = lanes == 1 ? results[0] : out.construct(x.type, results);
    stmts.push_back(out.leave(label, value));
    auto const block = out.block_expr(label, x.type, stmts);
    out.e.exprs[index_of(id)].node = out.e.at(block).node;
}
} // namespace

bool sgl::check::impl::has_float_remainders(checked_module const& m, flat_entry_point const& e)
{
    if (!is_known(e, e.body))
        return false;
    auto finder = remainder_finder{.m = m, .e = e};
    return !finder.find(e.at(e.body)).empty();
}

stmt_list sgl::check::impl::lower_float_remainders(flat_builder& out, stmt_list const& body)
{
    auto finder = remainder_finder{.m = out.m, .e = out.e};
    auto const found = finder.find(body);
    for (auto const id : found)
        lower_remainder(out, id);
    return body;
}

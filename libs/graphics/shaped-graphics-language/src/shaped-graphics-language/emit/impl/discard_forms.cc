#include "discard_forms.hh"

#include <shaped-graphics-language/builtins/texture_calls.hh>
#include <shaped-graphics-language/legalize/impl/walk.hh>

namespace
{
using namespace sgl;
using namespace sgl::check;

class judge
{
public:
    judge(checked_module const& m, flat_entry_point const& e)
      : _m(m), _e(e), _kept(cc::vector<bool>::create_filled(e.stmts.size(), false))
    {
    }

    cc::vector<bool> run() &&
    {
        (void)body(_e.body, false, false, false);
        return cc::move(_kept);
    }

private:
    /// Whether work a lost pixel would spend for nothing may run from the start of `range` on, where `after` says so of
    /// what follows the body, `broken` of what follows the `once`, the loop or the `switch` a `break` in it leaves, and
    /// `in_loop` that a loop holds it.
    [[nodiscard]] bool body(ast::range_of<flat_stmt_id> range, bool after, bool broken, bool in_loop)
    {
        if (!impl::is_known(_e, range))
            return true;
        auto const ids = _e.at(range);
        auto rest = after;
        for (auto k = ids.size(); k > 0; --k)
            rest = statement(ids[k - 1], rest, broken, in_loop);
        return rest;
    }

    [[nodiscard]] bool statement(flat_stmt_id id, bool after, bool broken, bool in_loop)
    {
        if (!impl::is_known(_e, id))
            return true;
        auto const& s = _e.at(id);
        return s.node.visit(
            [&](flat_let const& let) { return after || costly(let.value); },
            [&](flat_var const& var) { return after || costly(var.value); },
            [&](flat_assign const& a) { return after || costly_place(a.place) || costly(a.value); },
            [&](flat_print const& print)
            {
                auto result = after;
                for (auto const v : _e.at(print.values))
                    result = result || costly(v);
                return result;
            },
            [&](flat_eval const& v) { return after || costly(v.value); },
            [&](flat_if const& i)
            {
                if (discards_alone(i))
                    _kept[index_of(id)] = after || in_loop;
                auto const then_from = body(i.then_body, after, broken, in_loop);
                auto const else_from = body(i.else_body, after, broken, in_loop);
                return costly(i.condition) || then_from || else_from;
            },
            [&](flat_loop const& l) { return loop(l.body, false, after, in_loop); },
            [&](flat_while const& w) { return costly(w.condition) || loop(w.body, true, after, in_loop); },
            [&](flat_for const& f) { return costly(f.first) || costly(f.end) || loop(f.body, true, after, in_loop); },
            // a loop's alone, which is work of its own
            [&](flat_continue const&) { return true; },
            // a lost pixel goes on as a helper on every target, so what follows the discard runs
            [&](flat_discard const&) { return after; }, [&](flat_once const& o)
            { return body(o.body, after, after, in_loop); }, [&](flat_break const&) { return broken; },
            [&](flat_switch const& sw)
            {
                auto result = costly(sw.scrutinee) || body(sw.default_body, after, after, in_loop);
                for (auto const& arm : _e.at(sw.arms))
                    result = body(arm.body, after, after, in_loop) || result;
                return result;
            },
            [&](flat_return const& r) { return check::is_valid(r.value) && costly(r.value); },
            // the structured form's alone, which no text writes: what may hold anything is taken for work
            [&](flat_block const& b) { return unknown(b.body); }, //
            [&](flat_check const& c) { return unknown(c.body); }, [&](auto const&) { return true; });
    }

    /// Every discard in the loop's body meets the loop again, which is work of its own.
    /// A body that ends in a `break` or a `return` and holds no `continue` of its own runs at most once, and SGL's own
    /// IR keeps no loop of it: it is judged as a `once`, which `may_skip` says the loop's test may pass by.
    [[nodiscard]] bool loop(ast::range_of<flat_stmt_id> range, bool may_skip, bool after, bool in_loop)
    {
        if (runs_once(range))
            return body(range, after, after, in_loop) || (may_skip && after);
        return unknown(range);
    }

    /// What may hold anything is taken for work, and so is every discard in it.
    [[nodiscard]] bool unknown(ast::range_of<flat_stmt_id> range)
    {
        (void)body(range, true, true, true);
        return true;
    }

    [[nodiscard]] bool runs_once(ast::range_of<flat_stmt_id> range) const
    {
        if (!impl::is_known(_e, range))
            return false;
        auto const ids = _e.at(range);
        if (ids.empty() || !impl::is_known(_e, ids.back()))
            return false;
        auto const& last = _e.at(ids.back()).node;
        return (last.is<flat_break>() || last.is<flat_return>()) && !continues(range);
    }

    /// Whether a `continue` in `range` starts the loop around it again; a nested loop's is that loop's.
    [[nodiscard]] bool continues(ast::range_of<flat_stmt_id> range) const
    {
        if (!impl::is_known(_e, range))
            return true;
        for (auto const id : _e.at(range))
        {
            if (!impl::is_known(_e, id))
                return true;
            auto const& node = _e.at(id).node;
            // the structured form's, which no text writes, may hold one
            if (node.is<flat_continue>() || node.is<flat_block>() || node.is<flat_check>())
                return true;
            if (auto const* const i = node.try_as<flat_if>())
                if (continues(i->then_body) || continues(i->else_body))
                    return true;
            if (auto const* const o = node.try_as<flat_once>(); o != nullptr && continues(o->body))
                return true;
            if (auto const* const sw = node.try_as<flat_switch>())
            {
                if (continues(sw->default_body))
                    return true;
                for (auto const& arm : _e.at(sw->arms))
                    if (continues(arm.body))
                        return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool discards_alone(flat_if const& i) const
    {
        if (!impl::is_known(_e, i.then_body) || !impl::is_known(_e, i.else_body))
            return false;
        auto const then_body = _e.at(i.then_body);
        return _e.at(i.else_body).empty() && then_body.size() == 1 && impl::is_known(_e, then_body[0])
            && _e.at(then_body[0]).node.is<flat_discard>();
    }

    /// A place stored to reads nothing but its indexes.
    [[nodiscard]] bool costly_place(flat_expr_id id, int depth = 0) const
    {
        if (!impl::is_known(_e, id) || depth > impl::k_max_depth)
            return true;
        auto const& x = _e.at(id);
        if (auto const* const element = x.node.try_as<flat_buffer_element>())
            return costly(element->buffer, depth + 1) || costly(element->index, depth + 1);
        if (auto const* const element = x.node.try_as<flat_element>())
            return costly_place(element->object, depth + 1) || costly(element->index, depth + 1);
        if (auto const* const member = x.node.try_as<flat_member>())
            return costly_place(member->object, depth + 1);
        return false;
    }

    [[nodiscard]] bool costly(flat_expr_id id, int depth = 0) const
    {
        if (!check::is_valid(id))
            return false;
        if (!impl::is_known(_e, id) || depth > impl::k_max_depth)
            return true;
        auto const& x = _e.at(id);
        if (x.node.is<flat_buffer_element>() || x.node.is<flat_block>() || x.node.is<flat_by_target>())
            return true;
        if (auto const* const c = x.node.try_as<flat_call>(); c != nullptr && costly_call(*c))
            return true;
        auto result = false;
        impl::for_each_operand(_e, x, [&](flat_expr_id operand) { result = result || costly(operand, depth + 1); });
        return result;
    }

    [[nodiscard]] bool costly_call(flat_call const& c) const
    {
        // CHK-427: a body in the target's own text, which no judge here sees into
        if (c.text >= 0)
            return true;
        auto const* const record = _m.builtin_function(c.intrinsic);
        if (record == nullptr)
            return true;
        if (record->is_atomic || record->is_ray_query || (record->bytes_words > 0 && !record->is_bytes_store))
            return true;
        if (!record->is_texture_call)
            return false;
        using texture_op = builtins::texture::op;
        switch (builtins::texture::call::unpack(record->write.data).what)
        {
        case texture_op::size:
        case texture_op::layer_count:
        case texture_op::level_count:
        case texture_op::sample_count:
        case texture_op::image_store:
        case texture_op::image_size:
        case texture_op::image_layer_count:
        case texture_op::test_texel:
            return false;
        default:
            return true;
        }
    }

    checked_module const& _m;
    flat_entry_point const& _e;
    cc::vector<bool> _kept;
};
} // namespace

cc::vector<bool> sgl::emit::impl::discards_kept_branched(check::checked_module const& m, check::flat_entry_point const& e)
{
    return judge(m, e).run();
}

#include "dump.hh"

#include <clean-core/string/format.hh>

namespace
{
using namespace sgl;
using namespace sgl::check;

cc::string_view stage_text(stage s)
{
    return s == stage::none ? cc::string_view() : stage_name(s);
}

struct dumper
{
    checked_module const& m;
    cc::string out;

    void members(ast::range_of<member_info> range)
    {
        for (auto const& member : m.at(range))
            out.appendf(" ({}{} : {})", member.name, member.is_position ? "{@position}" : "", m.name_of(member.type));
    }

    void signature(function_info const& f)
    {
        for (auto const& p : m.at(f.parameters))
            out.appendf(" ({} : {})", p.name, m.name_of(p.type));
        if (!f.bindings.empty())
        {
            out += " (uses";
            for (auto const b : m.at(f.bindings))
                out.appendf(" {}", m.at(b).name);
            out += ")";
        }
        out.appendf(" -> {}", m.name_of(f.result));
    }

    void dump_symbol(symbol const& s)
    {
        // A synthesized constructor is its struct's, which the struct's own line already says.
        if (s.kind == symbol_kind::function && s.role == function_role::constructor)
            return;
        switch (s.kind)
        {
        case symbol_kind::structure:
            out += "(struct ";
            break;
        case symbol_kind::enumeration:
            out += "(enum ";
            break;
        case symbol_kind::function:
            out += "(fun ";
            break;
        case symbol_kind::binding:
            out += "(binding ";
            break;
        case symbol_kind::pipeline:
            out += "(pipeline ";
            break;
        case symbol_kind::constant:
            out += "(const ";
            break;
        case symbol_kind::test:
            out += "(test ";
            break;
        case symbol_kind::sampler:
            out += "(sampler ";
            break;
        case symbol_kind::alias:
            out += "(alias ";
            break;
        }
        out += s.name;

        if (s.state != symbol_state::checked)
        {
            out += s.state == symbol_state::failed ? " failed)\n" : " unfinished)\n";
            return;
        }
        if (is_valid(s.intrinsic) || is_valid(s.intrinsic_type))
            out += " builtin";
        if (s.kind == symbol_kind::function && m.functions[s.info].is_pure)
            out += " pure";
        if (!s.operator_spelling.empty())
            out.appendf(" operator:{}", s.operator_spelling);

        if (s.kind == symbol_kind::structure)
        {
            auto const& type = m.at(s.type);
            if (type.edge != stage::none)
                out.appendf(" {}", stage_text(type.edge));
            if (type.is_opaque)
                out += " opaque";
            members(type.members);
            // CHK-540: each case with its leaves, then each variant field at its words
            for (auto const& c : m.at(type.struct_cases))
            {
                out.appendf(" (case {}", c.name);
                if (c.leaf >= 0)
                    out.appendf(" leaf:{}", c.leaf);
                if (c.parent >= 0)
                    out.appendf(" in:{}", m.at(type.struct_cases)[c.parent].name);
                if (!c.is_buildable)
                    out += " view";
                out += ")";
            }
            for (auto const& v : m.at(type.variant_fields))
                out.appendf(" (variant {} : {} words:{}..<{})", v.name, m.name_of(v.type), v.word, v.word + v.word_count);
            if (type.has_cases() && !type.is_covered)
                out += " uncovered";
        }
        else if (s.kind == symbol_kind::enumeration)
        {
            for (auto const& c : m.at(m.at(s.type).cases))
                out.appendf(" ({} = {})", c.name, c.value);
        }
        else if (s.kind == symbol_kind::binding)
        {
            auto const& b = m.bindings[s.info];
            if (b.is_inline)
                out += " inline";
            members(b.members);
        }
        else if (s.kind == symbol_kind::function)
        {
            auto const& f = m.functions[s.info];
            if (f.entry_stage != stage::none)
                out.appendf(" {}", stage_text(f.entry_stage));
            signature(f);
        }
        out += ")\n";
    }

    void new_line(int indent)
    {
        out += "\n";
        for (auto i = 0; i < indent; ++i)
            out += " ";
    }

    static cc::string_view label_name(flat_entry_point const& e, label_id id)
    {
        return is_valid(id) && index_of(id) < e.labels.size() ? cc::string_view(e.at(id).name) : cc::string_view("?");
    }

    static cc::string_view local_name(flat_entry_point const& e, local_id id)
    {
        return is_valid(id) && index_of(id) < e.locals.size() ? cc::string_view(e.at(id).name) : cc::string_view("?");
    }

    /// `indent` is where the statement that holds the expression starts, which is what a block expression indents from.
    /// `is_broken` gives every argument of a construction a line of its own, which is how a returned struct reads.
    void dump_expr(flat_entry_point const& e, flat_expr_id id, int indent, bool is_broken = false)
    {
        if (!is_valid(id) || index_of(id) >= e.exprs.size())
        {
            out += "<none>";
            return;
        }
        auto const& x = e.at(id);
        auto const arguments = [&](ast::range_of<flat_expr_id> range, bool is_split)
        {
            for (auto const a : e.at(range))
            {
                if (is_split)
                    new_line(indent + 2);
                else
                    out += " ";
                dump_expr(e, a, indent);
            }
        };
        auto const operands = [&](cc::string_view name, flat_expr_id lhs, flat_expr_id rhs)
        {
            out.appendf("({} ", name);
            dump_expr(e, lhs, indent);
            out += " ";
            dump_expr(e, rhs, indent);
        };

        x.node.visit([&](flat_invalid const&) { out += "(invalid"; },
                     [&](flat_literal const& l)
                     {
                         // `1.0` and not `1`: the dump says float where the type is not in view; a float's value is
                         // the float it holds, the shortest text of which is its own
                         auto const* const literal_type = m.builtin_type_of(x.type);
                         auto const text = literal_type != nullptr && literal_type->leaf_kind == value_kind::scalar_float
                                             ? cc::format("{}", f32(l.value))
                                             : cc::format("{}", l.value);
                         auto const is_whole = !text.contains('.') && !text.contains('e') && !text.contains('n');
                         out.appendf("(lit {}{}", text, is_whole ? ".0" : "");
                     },
                     [&](flat_int_literal const& l)
                     {
                         if (l.is_unsigned)
                             out.appendf("(lit {}u", u32(l.value));
                         else
                             out.appendf("(lit {}", l.value);
                     },
                     [&](flat_wide_literal const& l) { out.appendf("(lit {}i64", i64(l.bits)); },
                     [&](flat_bool_literal const& l) { out.appendf("(lit {}", l.value ? "true" : "false"); },
                     [&](flat_buffer_element const& b) { operands("elem", b.buffer, b.index); },
                     [&](flat_written_word const& w)
                     {
                         out += "(written ";
                         dump_expr(e, w.word, indent);
                     },
                     [&](flat_buffer_length const& b)
                     {
                         out += "(length ";
                         dump_expr(e, b.buffer, indent);
                     },
                     [&](flat_element const& a) { operands("at", a.object, a.index); },
                     [&](flat_enum_value const& v)
                     {
                         auto const cases = m.at(m.at(x.type).cases);
                         auto const name = v.case_index >= 0 && v.case_index < cases.size()
                                             ? cc::string_view(cases[v.case_index].name)
                                             : cc::string_view("?");
                         out.appendf("(case .{}", name);
                     },
                     [&](flat_local_ref const& l) { out.appendf("(local {}", local_name(e, l.local)); },
                     [&](flat_binding_member const& b)
                     {
                         auto const& binding = m.bindings[m.at(b.binding).info];
                         out.appendf("(binding {} {}", m.at(b.binding).name, m.at(binding.members)[b.member].name);
                     },
                     [&](flat_file_sampler const& smp) { out.appendf("(sampler {}", m.at(smp.sampler).name); },
                     [&](flat_callable_base const& b) { out.appendf("(callable_base {}", m.at(b.table).name); },
                     [&](flat_member const& member)
                     {
                         out += "(member ";
                         dump_expr(e, member.object, indent);
                         auto const fields = is_valid(member.object) && index_of(member.object) < e.exprs.size()
                                               ? m.at(m.at(e.at(member.object).type).members)
                                               : cc::span<member_info const>();
                         auto const name_of = [&](i32 field)
                         { return field >= 0 && field < fields.size() ? cc::string_view(fields[field].name) : "?"; };
                         if (!member.is_swizzle())
                         {
                             out.appendf(" {}", name_of(member.member));
                             return;
                         }
                         out += " ";
                         for (auto i = 0; i < member.letters.count; ++i)
                             out += name_of(member.letters.fields[i]);
                     },
                     [&](flat_construct const& c)
                     {
                         out += "(construct";
                         arguments(c.arguments, is_broken);
                     },
                     [&](flat_call const& c)
                     {
                         out.appendf("(call{}{} {}", c.is_pure ? "" : ":effect", c.text >= 0 ? ":text" : "",
                                     m.at(c.callee).name);
                         arguments(c.arguments, false);
                     },
                     [&](flat_not const& n)
                     {
                         out += "(not ";
                         dump_expr(e, n.operand, indent);
                     },
                     [&](flat_and const& a) { operands("and", a.lhs, a.rhs); },
                     [&](flat_or const& o) { operands("or", o.lhs, o.rhs); },
                     [&](flat_block const& b)
                     {
                         out.appendf("(block ${}", label_name(e, b.label));
                         dump_body(e, b.body, indent + 4);
                     },
                     [&](flat_by_target const& both)
                     {
                         out += "(by_target native=";
                         dump_expr(e, both.native, indent);
                         out += " emulated=";
                         dump_expr(e, both.emulated, indent);
                     });
        out.appendf(" : {})", m.name_of(x.type));
    }

    void dump_body(flat_entry_point const& e, ast::range_of<flat_stmt_id> body, int indent)
    {
        for (auto const id : e.at(body))
        {
            new_line(indent);
            dump_stmt(e, id, indent);
        }
    }

    void dump_declaration(flat_entry_point const& e, cc::string_view keyword, local_id id, flat_expr_id value, int indent)
    {
        auto const is_known = is_valid(id) && index_of(id) < e.locals.size();
        auto const is_temporary = is_known && e.at(id).kind == local_kind::temporary;
        auto const type = is_known ? e.at(id).type : checked_module::error_type;
        out.appendf("({}{} {} : {}", keyword, is_temporary ? ":temporary" : "", local_name(e, id), m.name_of(type));
        if (is_valid(value))
        {
            out += " = ";
            dump_expr(e, value, indent);
        }
        out += ")";
    }

    void dump_arms(flat_entry_point const& e,
                   cc::string_view head,
                   flat_expr_id scrutinee,
                   ast::range_of<flat_arm> arms,
                   ast::range_of<flat_stmt_id> default_body,
                   int indent)
    {
        out.appendf("({} ", head);
        dump_expr(e, scrutinee, indent, true);
        for (auto const& arm : e.at(arms))
        {
            new_line(indent + 2);
            out += "(arm";
            for (auto const p : e.at(arm.patterns))
            {
                out += " ";
                dump_expr(e, p, indent + 2, true);
            }
            dump_body(e, arm.body, indent + 4);
            out += ")";
        }
        new_line(indent + 2);
        out += "(default";
        dump_body(e, default_body, indent + 4);
        out += "))";
    }

    void dump_stmt(flat_entry_point const& e, flat_stmt_id id, int indent)
    {
        auto const& s = e.at(id);
        s.node.visit([&](flat_let const& let) { dump_declaration(e, "let", let.local, let.value, indent); },
                     [&](flat_var const& var) { dump_declaration(e, "var", var.local, var.value, indent); },
                     [&](flat_assign const& a)
                     {
                         out += "(assign ";
                         dump_expr(e, a.place, indent);
                         out += " = ";
                         dump_expr(e, a.value, indent);
                         out += ")";
                     },
                     [&](flat_print const& p)
                     {
                         out += "(print";
                         for (auto const value : e.at(p.values))
                         {
                             out += " ";
                             dump_expr(e, value, indent);
                         }
                         out += ")";
                     },
                     [&](flat_eval const& v)
                     {
                         out += "(eval ";
                         dump_expr(e, v.value, indent);
                         out += ")";
                     },
                     [&](flat_if const& i)
                     {
                         out += "(if ";
                         dump_expr(e, i.condition, indent);
                         new_line(indent + 2);
                         out += "(then";
                         dump_body(e, i.then_body, indent + 4);
                         out += ")";
                         if (!i.else_body.empty())
                         {
                             new_line(indent + 2);
                             out += "(else";
                             dump_body(e, i.else_body, indent + 4);
                             out += ")";
                         }
                         out += ")";
                     },
                     [&](flat_block const& b)
                     {
                         out.appendf("(block ${}", label_name(e, b.label));
                         dump_body(e, b.body, indent + 2);
                         out += ")";
                     },
                     [&](flat_leave const& l)
                     {
                         out.appendf("(leave ${}", label_name(e, l.target));
                         if (is_valid(l.value))
                         {
                             out += " ";
                             dump_expr(e, l.value, indent, true);
                         }
                         out += ")";
                     },
                     [&](flat_loop const& l)
                     {
                         out.appendf("(loop ${}", label_name(e, l.label));
                         dump_body(e, l.body, indent + 2);
                         out += ")";
                     },
                     [&](flat_while const& w)
                     {
                         out.appendf("(while ${} ", label_name(e, w.label));
                         dump_expr(e, w.condition, indent);
                         dump_body(e, w.body, indent + 2);
                         out += ")";
                     },
                     [&](flat_for const& f)
                     {
                         out.appendf("(for ${} {} in ", label_name(e, f.label), local_name(e, f.index));
                         dump_expr(e, f.first, indent);
                         out += f.is_inclusive ? " ..= " : " ..< ";
                         dump_expr(e, f.end, indent);
                         dump_body(e, f.body, indent + 2);
                         out += ")";
                     },
                     [&](flat_continue const& c) { out.appendf("(continue ${})", label_name(e, c.target)); },
                     [&](flat_discard const&) { out += "(discard)"; },
                     [&](flat_once const& o)
                     {
                         out += "(once";
                         dump_body(e, o.body, indent + 2);
                         out += ")";
                     },
                     [&](flat_break const&) { out += "(break)"; },
                     [&](flat_case const& c) { dump_arms(e, "case", c.scrutinee, c.arms, c.default_body, indent); },
                     [&](flat_switch const& c) { dump_arms(e, "switch", c.scrutinee, c.arms, c.default_body, indent); },
                     [&](flat_return const& r)
                     {
                         out += "(return ";
                         dump_expr(e, r.value, indent, true);
                         out += ")";
                     },
                     [&](flat_check const& k)
                     {
                         auto const is_known_site = k.site >= 0 && k.site < e.check_sites.size();
                         out += is_known_site && e.check_sites[k.site].stops ? "(assert" : "(check";
                         dump_body(e, k.body, indent + 2);
                         out += ")";
                     });
    }

    void dump_entry_point(flat_entry_point const& e)
    {
        if (e.locals.empty())
        {
            out.appendf("(entry {} {} <no parameter>)\n", stage_text(e.entry_stage), e.name);
            return;
        }
        auto const& parameter = e.locals.front();
        out.appendf("(entry {} {} ({} : {})", stage_text(e.entry_stage), e.name, parameter.name,
                    m.name_of(parameter.type));
        if (!e.bindings.empty())
        {
            out += " (uses";
            for (auto const b : e.bindings)
                out.appendf(" {}", m.at(b).name);
            out += ")";
        }
        out.appendf(" -> {}", m.name_of(e.result));
        dump_body(e, e.body, 2);
        out += ")\n";
    }
};
} // namespace

cc::string sgl::check::dump(checked_module const& m)
{
    auto d = dumper{.m = m};
    // File by file, since an extension is declared after every file and would otherwise stand among a later file's
    auto last_file = i32(0);
    for (auto const& s : m.symbols)
        last_file = s.file > last_file ? s.file : last_file;
    for (auto file = i32(0); file <= last_file; ++file)
        for (auto const& s : m.symbols)
            if (s.file == file)
                d.dump_symbol(s);
    for (auto const& e : m.entry_points)
        d.dump_entry_point(e);
    return d.out;
}

cc::string sgl::check::dump_entry_points(checked_module const& m)
{
    auto d = dumper{.m = m};
    for (auto const& e : m.entry_points)
        d.dump_entry_point(e);
    return d.out;
}

cc::string sgl::check::dump_entry_point(checked_module const& m, flat_entry_point const& e)
{
    auto d = dumper{.m = m};
    d.dump_entry_point(e);
    return d.out;
}

cc::string sgl::check::dump_diagnostics(checked_module const& m)
{
    auto out = cc::string();
    for (auto const& d : m.diagnostics)
    {
        out.appendf("{} @{}:{}+{}", to_string(d.what.kind), d.file, d.what.where.offset, d.what.where.length);
        if (!d.detail.empty())
            out.appendf(" {}", d.detail);
        out += "\n";
    }
    return out;
}

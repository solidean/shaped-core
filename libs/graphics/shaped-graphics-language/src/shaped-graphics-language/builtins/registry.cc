#include "registry.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/hash.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/ast/build.hh>
#include <shaped-graphics-language/builtins/register.hh>
#include <shaped-graphics-language/syntax/parsed_file.hh>

using namespace sgl;
using namespace sgl::builtins;

namespace
{
/// One hash of a signature, alike for `cc::string` and `cc::string_view` spellings of it.
template <class Text>
u64 signature_hash(cc::string_view name, cc::span<Text const> parameters, cc::span<Text const> named_only)
{
    auto h = cc::make_hash(name, parameters.size());
    for (auto i = isize(0); i < parameters.size(); ++i)
        h = cc::make_hash(h, cc::string_view(parameters[i]), cc::string_view(named_only[i]));
    return h;
}

constexpr cc::string_view k_header
    = "// GENERATED FILE - DO NOT EDIT.\n"
      "//\n"
      "// The builtin half of SGL's prelude, written out from the C++ builtin registry:\n"
      "//     libs/graphics/shaped-graphics-language/src/shaped-graphics-language/builtins/\n"
      "// The compiler never opens this file: it generates the same text in memory.\n"
      "// This copy is committed so that the prelude can be read, reviewed and diffed.\n"
      "//\n"
      "// A hand edit FAILS `uv run dev.py check` (the `sgl-prelude` step) and the library's own tests.\n"
      "// To change a builtin, edit its record in the registry and regenerate this file:\n"
      "//     uv run dev.py check sgl-prelude --fix\n"
      "// which runs\n"
      "//     uv run dev.py run sgl -- prelude --write libs/graphics/shaped-graphics-language/prelude/builtins.sgl\n"
      "//\n"
      "// Every declaration is @builtin: the registry record behind it says how it evaluates and how each target "
      "spells it.\n"
      "// Prelude code that needs no C++ is hand-written, next to this file in core.sgl.\n";

/// The name an expression in a type position is, when it is a bare name.
cc::string_view type_name_at(parsed_file const& file, ast::file_ast const& ast, ast::expr_id type)
{
    if (!ast::is_valid(type))
        return {};
    auto const* const n = ast.at(type).node.try_as<ast::name>();
    return n != nullptr ? file.text_of(n->where) : cc::string_view();
}

/// The whole text of a type position, which is how a resource pattern is keyed.
cc::string_view type_text_at(parsed_file const& file, ast::file_ast const& ast, ast::expr_id type)
{
    return ast::is_valid(type) ? file.text_of(file.at(ast.at(type).form).where) : cc::string_view();
}
} // namespace

cc::string_view type_record::spelled_in(language l) const
{
    switch (l)
    {
    case language::hlsl:
        return hlsl;
    case language::wgsl:
        return wgsl;
    case language::msl:
        return msl;
    }
    return {};
}

cc::string_view function_record::called_in(language l) const
{
    auto const& own = l == language::hlsl ? write.hlsl : (l == language::wgsl ? write.wgsl : write.msl);
    if (!own.empty())
        return own;
    return write.text.empty() ? cc::string_view(name) : cc::string_view(write.text);
}

cc::span<cc::string_view const> function_record::names_in(language l) const
{
    switch (l)
    {
    case language::hlsl:
        return write.hlsl_names;
    case language::wgsl:
        return write.wgsl_names;
    case language::msl:
        return write.msl_names;
    }
    return {};
}

bool function_record::writes_name(language l, cc::string_view name) const
{
    if (write.kind == spelling_kind::call && called_in(l) == name)
        return true;
    for (auto const n : names_in(l))
        if (n == name)
            return true;
    return false;
}

builtin_type_id registry::add(type_record record)
{
    items.push_back({.kind = registry_item::kind_t::type, .index = i32(types.size())});
    types.push_back(cc::move(record));
    return builtin_type_id(types.size() - 1);
}

builtin_id registry::add(function_record record)
{
    items.push_back({.kind = registry_item::kind_t::function, .index = i32(functions.size())});
    functions.push_back(cc::move(record));
    return builtin_id(functions.size() - 1);
}

void registry::add_comment(cc::string_view text)
{
    items.push_back({.kind = registry_item::kind_t::comment, .comment = text});
}

void registry::add_declaration(cc::string_view text)
{
    items.push_back({.kind = registry_item::kind_t::declaration, .comment = text});
}

cc::string registry::prelude_text() const
{
    auto out = cc::string(k_header);
    auto const doc = [&](cc::string_view lines)
    {
        if (!lines.empty())
            out.appendf("{}\n", lines);
    };
    auto previous = registry_item::kind_t::comment;
    for (auto const& item : items)
    {
        switch (item.kind)
        {
        case registry_item::kind_t::comment:
            out.appendf("\n{}\n", item.comment);
            break;
        case registry_item::kind_t::declaration:
            out.appendf("\n{}\n", item.comment);
            break;
        case registry_item::kind_t::type:
            // a struct with a block needs the empty line, and one without reads better with it
            if (previous != registry_item::kind_t::comment)
                out += "\n";
            doc(types[item.index].doc);
            out.appendf("@shadowable(false)\n@builtin {}\n", types[item.index].declaration);
            break;
        case registry_item::kind_t::function:
            if (previous == registry_item::kind_t::type || previous == registry_item::kind_t::declaration)
                out += "\n";
            doc(functions[item.index].doc);
            out.appendf("@builtin {}\n", functions[item.index].signature);
            break;
        }
        previous = item.kind;
    }
    return out;
}

void registry::finalize()
{
    parsed = parse(prelude_text());
    parsed_ast = ast::build(parsed);
    auto const& file = parsed;
    auto const& ast = parsed_ast;
    CC_ASSERT(file.diagnostics.empty() && ast.diagnostics.empty(), "a builtin record whose SGL text does not parse");

    auto const declarations = ast.at(ast.declarations);
    auto next = isize(0);
    // types first, so a signature may name a type registered behind it
    for (auto const& item : items)
    {
        if (item.kind == registry_item::kind_t::comment)
            continue;
        CC_ASSERT(next < declarations.size(), "a builtin record that is no declaration");
        auto const& d = ast.at(declarations[next++]);
        if (item.kind != registry_item::kind_t::type)
            continue;
        auto const* const s = d.node.try_as<ast::struct_decl>();
        auto const* const e = d.node.try_as<ast::enum_decl>();
        CC_ASSERT(s != nullptr || e != nullptr, "a builtin type record that is no struct and no enum");
        types[item.index].name = file.text_of(s != nullptr ? s->name : e->name);
    }
    CC_ASSERT(next == declarations.size(), "a builtin record that is more than one declaration");

    next = 0;
    for (auto const& item : items)
    {
        if (item.kind == registry_item::kind_t::comment)
            continue;
        auto const& d = ast.at(declarations[next++]);
        if (item.kind != registry_item::kind_t::function)
            continue;
        auto const* const f = d.node.try_as<ast::fun_decl>();
        CC_ASSERT(f != nullptr, "a builtin function record that is no fun");
        auto& record = functions[item.index];
        record.name = file.text_of(f->name);
        record.parameters.clear();
        record.named_only.clear();
        for (auto const& p : ast.at(f->parameters))
        {
            auto const text = type_text_at(file, ast, p.type);
            CC_ASSERT(!text.empty(), "a builtin signature with a parameter that has no type");
            record.parameters.push_back(cc::string(text));
            record.named_only.push_back(p.is_named_only ? cc::string(file.text_of(p.name)) : cc::string());
        }
        record.result = find_type(type_name_at(file, ast, f->return_type));
        CC_ASSERT(is_valid(record.result) || !ast::is_valid(f->return_type) || record.gives_prelude_struct,
                  "a builtin signature whose result is no registered type");
        CC_ASSERT(record.evaluate != nullptr, "a builtin function without an evaluator");
        CC_ASSERT(record.write.kind != spelling_kind::custom || record.write.custom != nullptr, "a custom spelling "
                                                                                                "without a writer");
    }

    functions_by_name.clear();
    functions_by_signature.clear();
    for (auto i = isize(0); i < functions.size(); ++i)
    {
        auto const& f = functions[i];
        functions_by_name[f.name].push_back(builtin_id(i));
        functions_by_signature[signature_hash<cc::string>(f.name, f.parameters, f.named_only)].push_back(builtin_id(i));
    }

    language const languages[] = {language::hlsl, language::wgsl, language::msl};
    for (auto const l : languages)
    {
        auto& names = written_names[u8(l)];
        names.clear();
        for (auto const& f : functions)
        {
            if (f.write.kind == spelling_kind::call)
                names.insert(f.called_in(l));
            for (auto const n : f.names_in(l))
                names.insert(n);
        }
    }
}

builtin_type_id registry::find_type(cc::string_view name) const
{
    for (auto i = isize(0); i < types.size(); ++i)
        if (!name.empty() && types[i].name == name)
            return builtin_type_id(i);
    return builtin_type_id::none;
}

bool sgl::builtins::is_ieee_fixed(registry const& r, function_record const& record)
{
    cc::string_view const name = record.name;
    // a conversion, and a construction, which only places its operands
    if (name.starts_with("convert_") || is_valid(r.find_type(name)))
        return true;
    // a product of matrices sums products, which IEEE 754 does not fix as one operation
    if (name.starts_with("multiply_mat"))
        return false;
    // each name stands alone or with the suffix of its type, `add_half` or `min_scalar_double2`
    for (auto const exact :
         {cc::string_view("add"), cc::string_view("subtract"), cc::string_view("multiply"), cc::string_view("divide"),
          cc::string_view("negate"), cc::string_view("identity"), cc::string_view("sqrt"),
          cc::string_view("nearest_sqrt"), cc::string_view("fma"), cc::string_view("abs"), cc::string_view("floor"),
          cc::string_view("ceil"), cc::string_view("trunc"), cc::string_view("round"), cc::string_view("min"),
          cc::string_view("max"), cc::string_view("sign")})
        if (name == exact || (name.starts_with(exact) && name.size() > exact.size() && name[exact.size()] == '_'))
            return true;
    return false;
}

bool sgl::builtins::has_stated_precision(registry const& r, function_record const& record)
{
    if (!is_valid(record.result))
        return false;
    auto const kind = r.at(record.result).leaf_kind;
    if (kind != check::value_kind::scalar_float && kind != check::value_kind::scalar_half)
        return false;
    for (auto const name :
         {cc::string_view("sin"), cc::string_view("cos"), cc::string_view("tan"), cc::string_view("asin"),
          cc::string_view("acos"), cc::string_view("atan"), cc::string_view("atan2"), cc::string_view("sinh"),
          cc::string_view("cosh"), cc::string_view("tanh"), cc::string_view("exp"), cc::string_view("exp2"),
          cc::string_view("log"), cc::string_view("log2"), cc::string_view("pow"), cc::string_view("inverse_sqrt")})
        if (record.name == name)
            return true;
    return false;
}

builtin_id registry::find_function(cc::string_view name,
                                   cc::span<cc::string_view const> parameters,
                                   cc::span<cc::string_view const> named_only) const
{
    CC_ASSERT(named_only.size() == parameters.size(), "one named-only name, or an empty one, per parameter");
    auto const* const overloads = functions_by_signature.get_ptr(signature_hash(name, parameters, named_only));
    if (overloads == nullptr)
        return builtin_id::none;
    for (auto const id : *overloads)
    {
        auto const& f = at(id);
        if (f.name != name || f.parameters.size() != parameters.size())
            continue;
        auto is_match = true;
        for (auto k = isize(0); k < parameters.size(); ++k)
            is_match = is_match && f.parameters[k] == parameters[k] && f.named_only[k] == named_only[k];
        if (is_match)
            return id;
    }
    return builtin_id::none;
}

bool registry::has_function_named(cc::string_view name) const
{
    return functions_by_name.contains(name);
}

cc::string sgl::builtins::wrapped(written w, precedence needed)
{
    return w.binds < needed ? cc::format("({})", w.text) : cc::move(w.text);
}

written sgl::builtins::write_infix(cc::string_view op, precedence own, written lhs, written rhs)
{
    // A bitwise operand is parenthesized unless it is unary: WGSL takes nothing looser, and DXC's
    // `-Wbitwise-op-parentheses` refuses `a & b | c`.
    // A comparison does not chain in WGSL, so a comparison under another one is parenthesized on either side.
    auto const is_bitwise = own == precedence::bitwise;
    auto const left = is_bitwise ? precedence::unary : own == precedence::comparison ? precedence(u8(own) + 1) : own;
    auto const right = is_bitwise ? precedence::unary : precedence(u8(own) + 1);
    return {.text = cc::format("{} {} {}", wrapped(cc::move(lhs), left), op, wrapped(cc::move(rhs), right)),
            .binds = own};
}

spelling sgl::builtins::infix(cc::string_view op)
{
    auto binds = precedence::comparison;
    if (op == "+" || op == "-")
        binds = precedence::additive;
    else if (op == "*" || op == "/" || op == "%")
        binds = precedence::multiplicative;
    else
        CC_ASSERT(op == "<" || op == "<=" || op == ">" || op == ">=" || op == "==" || op == "!=",
                  "an operator no target has a level for");
    return {.kind = spelling_kind::infix, .text = op, .binds = binds};
}

registry sgl::builtins::make_registry()
{
    auto result = registry();
    register_builtins(result);
    result.finalize();
    state_derivatives(result);
    return result;
}

registry const& sgl::builtins::default_registry()
{
    static auto const instance = make_registry();
    return instance;
}

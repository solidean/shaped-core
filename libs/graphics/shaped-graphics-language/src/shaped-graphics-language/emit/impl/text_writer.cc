#include "dialect.hh"
#include "discard_forms.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/from_string.hh>
#include <clean-core/string/to_string.hh>
#include <shaped-graphics-language/check/source_lines.hh>
#include <shaped-graphics-language/legalize/impl/walk.hh>

namespace
{
using namespace sgl;
using namespace sgl::check;
using namespace sgl::emit;
using namespace sgl::emit::impl;

using level = builtins::precedence;
using rendered = builtins::written;

/// The bits of a non-finite `value` of `kind`, a float's, a half's or a double's (EMIT-287).
u64 non_finite_bits(f64 value, value_kind kind)
{
    if (kind == value_kind::scalar_double)
        return cc::bit_cast<u64>(value);
    auto const bits = cc::bit_cast<u32>(f32(value));
    if (kind != value_kind::scalar_half)
        return bits;
    return ((bits >> 16) & 0x8000u) | 0x7c00u | ((bits & 0x7fffffu) != 0 ? 0x200u : 0u);
}

/// WGSL's helper that gives a non-finite value through a `let`, which is no const-expression, so creating the shader
/// folds nothing it would refuse (EMIT-287).
cc::string wgsl_non_finite_name(u64 bits, value_kind kind)
{
    return cc::format("sgl_non_finite_{}_{:x}", kind == value_kind::scalar_half ? "f16" : "f32", bits);
}

/// A NaN or an infinity, written through its bits, since no target has a literal of one (EMIT-287).
cc::string non_finite_text(f64 value, value_kind kind, builtins::language language)
{
    auto const bits = non_finite_bits(value, kind);
    auto const is_half = kind == value_kind::scalar_half;
    switch (language)
    {
    case builtins::language::hlsl:
        if (kind == value_kind::scalar_double)
            return cc::format("asdouble({:#010x}u, {:#010x}u)", u32(bits), u32(bits >> 32));
        return is_half ? cc::format("asfloat16(uint16_t({:#06x}u))", bits) : cc::format("asfloat({:#010x}u)", bits);
    case builtins::language::msl:
        return is_half ? cc::format("as_type<half>(ushort({:#06x}))", bits)
                       : cc::format("as_type<float>({:#010x}u)", bits);
    case builtins::language::wgsl:
        return cc::format("{}()", wgsl_non_finite_name(bits, kind));
    }
    return {};
}

/// Shortest text that reads back as `value`, always with a decimal point: `1.0`, `0.45`, `1.0e+20` (EMIT-49).
/// A float's is the shortest that reads back as the float, also where a target reads it as a double first and rounds
/// that, as HLSL's literal and WGSL's abstract float are; a double's or a half's reads back as the double.
/// `value` must be finite.
cc::string literal_text(f64 value, bool is_float)
{
    auto text = cc::to_string(value);
    if (is_float)
    {
        auto shortest = cc::to_string(f32(value));
        auto const read = cc::from_string<f64>(shortest);
        if (read.has_value() && f32(read.value()) == f32(value))
            text = cc::move(shortest);
    }
    if (text.contains('.'))
        return text;
    auto const exponent = text.find('e');
    if (exponent < 0)
        text += ".0";
    else
        text.insert_range_at(exponent, ".0");
    return text;
}

/// `-2147483648` is no literal anywhere: it is a minus in front of a number that does not fit.
cc::string int_literal_text(i32 value)
{
    if (value == -2147483647 - 1)
        return "(-2147483647 - 1)";
    return cc::to_string(value);
}

/// A 64-bit integer literal of `kind` in `language`, suffixed so no target reads it as 32 bits (EMIT-190):
/// `5LL` and `5ULL` in HLSL, `5L` and `5UL` in MSL, whose long is 64 bits.
/// The most negative long is a minus in front of a number that does not fit, as for an int.
cc::string wide_literal_text(u64 bits, value_kind kind, builtins::language language)
{
    auto const is_hlsl = language == builtins::language::hlsl;
    if (kind == value_kind::scalar_ulong)
        return cc::format("{}{}", bits, is_hlsl ? "ULL" : "UL");
    auto const suffix = is_hlsl ? "LL" : "L";
    if (bits == u64(1) << 63)
        return cc::format("(-9223372036854775807{0} - 1{0})", suffix);
    return cc::format("{}{}", i64(bits), suffix);
}

struct writer
{
    plan& p;
    dialect const& d;
    cc::string out;
    /// How many levels the next line is indented by; the body of the function is level 1.
    int depth = 1;
    /// The entry point holds a `@coherent` member (EMIT-150).
    bool is_device_coherent = false;
    /// The images the entry point loads a texel of, where the target fences a store before a load (EMIT-151).
    cc::vector<flat_binding_member> fenced_images;
    /// EMIT-265: each acceleration structure a `trace_hit` under the `nvapi` fill traced through, by the expression it
    /// was named by there, and the constant local the trace pinned it in, which its hit object's invocation names.
    cc::vector<cc::pair<flat_expr_id, cc::string>> pinned_structures;
    /// EMIT-174: a member held as pieces that a write reaches into, and the local it is gathered in meanwhile.
    flat_expr_id gathered_member = flat_expr_id::none;
    cc::string gathered_name;
    /// EMIT-272: the body read an acceleration member by its address, which the host then fills.
    bool reads_acceleration_by_address = false;
    /// EMIT-302, a DXC workaround: the locals the bodies of the loops around the current statement write or declare,
    /// and their indexes.
    cc::vector<check::local_id> loop_varying;
    /// EMIT-296: parallel to the entry point's statements, each `if` that only discards and stays a branch, where the
    /// target writes a discard with its condition.
    cc::vector<bool> kept_branched;

    /// EMIT-181: the files the line table reads, and the statement whose source line the next line writes.
    options const& sources;
    check::source_lines origins;
    flat_stmt const* current = nullptr;
    cc::vector<line_origin> lines;
    /// The text's lines up to `counted`, which the next emitted line number counts on from.
    isize counted = 0;
    i32 newlines = 0;
    /// EMIT-182: the source line the target's compiler takes the next line for, and the calls the last comment named.
    source_line assumed;
    cc::vector<source_line> commented;
    /// The statement just begun, until its first line is written.
    flat_stmt const* unwritten = nullptr;
    /// The name a target writes member `name` of struct `type` with, which the plan may have renamed.
    [[nodiscard]] cc::string_view member_of(type_id type, cc::string_view name) const
    {
        auto const k = p.struct_of_type[index_of(type)];
        if (k >= 0)
            for (auto const& m : p.structs[k].members)
                if (m.source_name == name)
                    return m.name;
        return name;
    }

    static void indent(cc::string& text, int levels)
    {
        for (auto i = 0; i < levels; ++i)
            text += k_indent;
    }

    void line(cc::string_view text)
    {
        if (current != nullptr && !sources.files.empty())
            map_line(origins.origin_of(p.e, *current));
        indent(out, depth);
        out += text;
        out += "\n";
        if (assumed.file >= 0)
        {
            ++assumed.line;
            for (auto const c : text)
                assumed.line += c == '\n' ? 1 : 0;
        }
    }

    /// The line the text's next line is, counted from 1.
    [[nodiscard]] i32 next_line()
    {
        for (; counted < out.size(); ++counted)
            newlines += out[counted] == '\n' ? 1 : 0;
        return newlines + 1;
    }

    /// The name of `file` without its directories, which a comment is short enough with.
    [[nodiscard]] cc::string_view base_name_of(i32 file) const
    {
        auto const name = origins.name_of(file);
        auto start = name.size();
        while (start > 0 && name[start - 1] != '/' && name[start - 1] != '\\')
            --start;
        return name.subview({.offset = start, .size = name.size() - start});
    }

    /// Records where the next line came from, behind the comment and the `#line` that say so where the target has them.
    void map_line(line_origin o)
    {
        if (o.at.file < 0)
            return;
        // only a statement's first line says where it is: a brace or an `else` after it is no line of its own
        auto const is_first = unwritten == current;
        unwritten = nullptr;
        if (is_first && sources.write_directives && d.has_line_directives())
        {
            if (!ast::impl::is_equal(o.inlined_from, commented))
            {
                commented = o.inlined_from;
                if (!o.inlined_from.empty())
                {
                    indent(out, depth);
                    out += "// inlined from";
                    for (auto i = isize(0); i < o.inlined_from.size(); ++i)
                        out.appendf("{} {}:{}", i == 0 ? "" : " >", base_name_of(o.inlined_from[i].file),
                                    o.inlined_from[i].line);
                    out += "\n";
                    if (assumed.file >= 0)
                        ++assumed.line;
                }
            }
            if (assumed != o.at)
                write_directive(o.at);
        }
        o.emitted = next_line();
        lines.push_back(cc::move(o));
    }

    /// `#line` naming `at` (EMIT-182), from which the target counts the lines after it.
    void write_directive(check::source_line at)
    {
        out.appendf("#line {} \"", at.line);
        // a `#line` name is a string literal, so a Windows path's backslashes are escaped
        for (auto const c : origins.name_of(at.file))
        {
            if (c == '\\' || c == '"')
                out += '\\';
            out += c;
        }
        out += "\"\n";
        assumed = at;
    }

    /// `head` and the brace that opens its body, where the target puts it.
    void open(cc::string_view head)
    {
        if (d.is_c_like())
        {
            line(head);
            line("{");
        }
        else
            line(cc::format("{} {{", head));
        ++depth;
    }

    /// Closes one body and opens the next under `head`: an `else`.
    void reopen(cc::string_view head)
    {
        --depth;
        if (d.is_c_like())
        {
            line("}");
            line(head);
            line("{");
        }
        else
            line(cc::format("}} {} {{", head));
        ++depth;
    }

    void close(cc::string_view tail = "")
    {
        --depth;
        line(cc::format("}}{}", tail));
    }

    cc::string condition_text(cc::string_view keyword, cc::string_view condition) const
    {
        return d.is_c_like() ? cc::format("{} ({})", keyword, condition) : cc::format("{} {}", keyword, condition);
    }

    static cc::string wrapped(rendered r, level needed) { return builtins::wrapped(cc::move(r), needed); }

    /// `&&` and `||` never stand bare inside each other: WGSL refuses the mix, and no reader should need the ladder.
    static rendered logical(cc::string_view op, level own, rendered lhs, rendered rhs)
    {
        auto const needed_left = lhs.binds == own ? own : level::comparison;
        return {.text = cc::format("{} {} {}", wrapped(cc::move(lhs), needed_left), op,
                                   wrapped(cc::move(rhs), level::comparison)),
                .binds = own};
    }

    /// EMIT-297: HLSL's `and(a, b)` / `or(a, b)` evaluate `b` whether or not `a` decides, which is the short circuit's
    /// meaning where `b` is pure.
    static rendered logical_call(cc::string_view name, rendered lhs, rendered rhs)
    {
        return {.text = cc::format("{}({}, {})", name, lhs.text, rhs.text), .binds = level::primary};
    }

    /// A value, rather than a resource, an atomic or a trace: what a pure operand holds at every node.
    [[nodiscard]] bool is_value_type(type_id type, int depth = 0) const
    {
        if (!is_valid(type) || index_of(type) >= p.m.types.size() || depth > check::impl::k_max_depth)
            return false;
        auto const& t = p.m.at(type);
        switch (t.kind)
        {
        case type_kind::structure:
        case type_kind::enumeration:
            return true;
        case type_kind::array:
            return is_value_type(t.element, depth + 1);
        default:
            return false;
        }
    }

    /// EMIT-297: evaluating `id` where it may be skipped cannot be told from skipping it.
    /// It has no effect, it has a value for every operand (no EVAL-84 or EVAL-87 builtin, no element at an index, no
    /// buffer element), it takes no derivative and asks nothing of the invocations beside it, and it reads only
    /// literals, locals and constant memory, which nothing the left operand does can change.
    [[nodiscard]] bool is_pure_operand(flat_expr_id id, int depth = 0) const
    {
        if (!check::impl::is_known(p.e, id) || depth > check::impl::k_max_depth)
            return false;
        auto const& x = p.e.at(id);
        if (!is_value_type(x.type) || writes_lines(id))
            return false;
        auto const operands_pure = [&]
        {
            auto result = true;
            check::impl::for_each_operand(
                p.e, x, [&](flat_expr_id operand) { result = result && is_pure_operand(operand, depth + 1); });
            return result;
        };
        if (x.node.is<flat_literal>() || x.node.is<flat_int_literal>() || x.node.is<flat_wide_literal>()
            || x.node.is<flat_bool_literal>() || x.node.is<flat_enum_value>() || x.node.is<flat_local_ref>())
            return true;
        // a constant block's member; workgroup memory is another invocation's to write
        if (auto const* const b = x.node.try_as<flat_binding_member>())
            return !b->is_workgroup;
        if (auto const* const c = x.node.try_as<flat_call>())
        {
            auto const* const record = p.m.builtin_function(c->intrinsic);
            if (c->text >= 0 || !c->is_pure || c->is_active_lanes || record == nullptr
                || record->undefined_when != nullptr || record->bytes_words > 0 || record->uses_derivatives
                || record->is_texture_call || record->is_barrier || record->is_atomic || record->is_image_store
                || record->is_bytes_store || record->is_subgroup_operation || record->is_quad_operation
                || record->is_uniform_load || record->differs_between_invocations || record->takes_element
                || record->declares_only || record->writes_through != builtins::written_argument::none)
                return false;
            return operands_pure();
        }
        if (x.node.is<flat_member>() || x.node.is<flat_construct>() || x.node.is<flat_not>() || x.node.is<flat_and>()
            || x.node.is<flat_or>())
            return operands_pure();
        return false;
    }

    /// True when writing `id` puts lines in front of the statement that holds it: a struct built member by member, or
    /// a builtin whose writer says it may in this language.
    /// Such an expression cannot stand where it is evaluated more than once, or behind an `else`.
    bool writes_lines(flat_expr_id id) const
    {
        auto const& x = p.e.at(id);
        if (needs_member_assignment(x))
            return true;
        if (auto const* const c = x.node.try_as<flat_call>())
        {
            // CHK-427: a body in a target's own text is lines alone
            if (c->text >= 0)
                return true;
            if (auto const* const record = p.m.builtin_function(c->intrinsic);
                record != nullptr && record->write.writes_lines != nullptr && record->write.writes_lines(d.language()))
                return true;
        }
        auto result = false;
        check::impl::for_each_operand(p.e, x, [&](flat_expr_id operand) { result = result || writes_lines(operand); });
        return result;
    }

    /// An atomic call in HLSL, which hands its value before through an out parameter a statement of its own declares.
    [[nodiscard]] bool is_hlsl_atomic(flat_expr_id id) const
    {
        if (d.language() != builtins::language::hlsl)
            return false;
        auto const* const c = p.e.at(id).node.try_as<flat_call>();
        auto const* const record = c != nullptr ? p.m.builtin_function(c->intrinsic) : nullptr;
        if (record == nullptr || !record->is_atomic)
            return false;
        // the device's own float atomic is one call whose value is the whole of it, as vulkan writes it
        if (p.native_float_atomics && !p.e.at(c->arguments).empty())
            if (auto const& t = p.m.at(p.e.at(p.e.at(c->arguments)[0]).type);
                t.kind == check::type_kind::atomic && p.m.name_of(t.element) == builtins::k_float)
                return false;
        return true;
    }

    /// The image member whose texel `x` loads or, with `is_store`, stores; null for any other expression.
    /// An element of a binding array of images is its array's member.
    [[nodiscard]] flat_binding_member const* image_accessed_by(flat_expr const& x, bool is_store) const
    {
        auto const* const c = x.node.try_as<flat_call>();
        auto const* const record = c != nullptr ? p.m.builtin_function(c->intrinsic) : nullptr;
        if (record == nullptr || p.e.at(c->arguments).empty())
            return nullptr;
        if (is_store ? !record->is_image_store : record->is_image_store || record->name != "load")
            return nullptr;
        auto const image = p.e.at(c->arguments)[0];
        if (p.m.at(p.e.at(image).type).kind != check::type_kind::image)
            return nullptr;
        auto member = image;
        if (auto const* const element = p.e.at(member).node.try_as<flat_element>())
            member = element->object;
        return p.e.at(member).node.try_as<flat_binding_member>();
    }
    [[nodiscard]] flat_binding_member const* image_loaded_by(flat_expr const& x) const
    {
        return image_accessed_by(x, false);
    }

    /// `img.fence();` behind a store to an image the entry point also loads, so this thread's later load sees it.
    void fence_after(flat_expr_id id)
    {
        auto const* const b = image_accessed_by(p.e.at(id), true);
        if (b == nullptr)
            return;
        for (auto const& loaded : fenced_images)
            if (loaded.binding == b->binding && loaded.member == b->member)
            {
                auto const* const c = p.e.at(id).node.try_as<flat_call>();
                line(cc::format("{}.fence();", wrapped(expr(p.e.at(c->arguments)[0]), level::primary)));
                return;
            }
    }

    /// EMIT-230: a literal of any scalar type, or an array or a vector built of nothing else.
    [[nodiscard]] bool is_constant_leaf(flat_expr_id id) const
    {
        auto const& x = p.e.at(id);
        if (x.node.is<flat_literal>() || x.node.is<flat_int_literal>() || x.node.is<flat_wide_literal>()
            || x.node.is<flat_bool_literal>())
            return true;
        auto const* const c = x.node.try_as<flat_construct>();
        if (c == nullptr || !(is_array(x.type) || (is_builtin_type(p.m, x.type) && p.m.at(x.type).has_swizzles)))
            return false;
        for (auto const a : p.e.at(c->arguments))
            if (!is_constant_leaf(a))
                return false;
        return true;
    }

    /// `{a, b, c}` of an array whose leaves are constants, nested per dimension.
    [[nodiscard]] cc::string initializer_of(flat_expr_id id)
    {
        auto const& x = p.e.at(id);
        if (!is_array(x.type))
            return expr(id).text;
        auto out = cc::string("{");
        auto const arguments = p.e.at(x.node.as<flat_construct>().arguments);
        for (auto i = isize(0); i < arguments.size(); ++i)
            out.appendf("{}{}", i == 0 ? "" : ", ", initializer_of(arguments[i]));
        out += "}";
        return out;
    }

    bool needs_member_assignment(flat_expr const& x) const
    {
        return x.node.is<flat_construct>() && !is_builtin_type(p.m, x.type)
            && (!d.has_struct_constructor() || has_pieces(x.type));
    }

    /// EMIT-174: whether `type` is an edge struct holding an array or a matrix as one member per piece.
    [[nodiscard]] bool has_pieces(type_id type) const
    {
        if (!is_valid(type) || is_builtin_type(p.m, type) || p.m.at(type).kind != type_kind::structure
            || p.struct_of_type[index_of(type)] < 0)
            return false;
        for (auto const& m : p.structs[p.struct_of_type[index_of(type)]].members)
            if (m.pieces > 0)
                return true;
        return false;
    }

    /// EMIT-174: `raw`, an edge struct's member held as one member per piece, rebuilt into the value of `type`.
    /// `is_local`: always into a mutable local, which a matrix otherwise is not.
    cc::string rebuilt_from_pieces(type_id type, cc::string_view raw, bool is_local = false)
    {
        if (is_array(type))
        {
            auto const name = p.names.mint("gathered");
            auto declaration = cc::string();
            d.write_local(
                declaration,
                {.name = name, .type = type_text(p, d, type), .dimensions = array_dimensions(p, type), .is_mut = true});
            line(declaration);
            auto const element = p.m.at(type).element;
            auto const is_words = is_word_split(p, element);
            for (auto i = isize(0); i < isize(p.m.at(type).count); ++i)
                line(cc::format("{}[{}] = {};", name, i,
                                is_words ? joined_words(element, raw, i32(i) * word_pieces(p, element))
                                         : cc::format("{}_{}", raw, i)));
            return name;
        }
        if (is_word_split(p, type))
        {
            auto const text = joined_words(type, raw, 0);
            if (!is_local)
                return text;
            auto const name = p.names.mint("gathered");
            auto declaration = cc::string();
            d.write_local(declaration, {.name = name, .type = type_text(p, d, type), .value = text, .is_mut = true});
            line(declaration);
            return name;
        }
        // a matrix from its columns, which HLSL's constructor reads as rows
        auto const n = p.m.name_of(type) == "mat2" ? 2 : p.m.name_of(type) == "mat3" ? 3 : 4;
        auto text = cc::format("{}(", type_text(p, d, type));
        for (auto i = 0; i < n; ++i)
            text.appendf("{}{}_{}", i == 0 ? "" : ", ", raw, i);
        text += ")";
        if (d.language() == builtins::language::hlsl)
            text = cc::format("transpose({})", text);
        if (!is_local)
            return text;
        auto const name = p.names.mint("gathered");
        auto declaration = cc::string();
        d.write_local(declaration, {.name = name, .type = type_text(p, d, type), .value = text, .is_mut = true});
        line(declaration);
        return name;
    }

    /// `text` without an outermost `transpose(...)` around all of it; empty where there is none.
    [[nodiscard]] static cc::string_view transposed_inner(cc::string_view text)
    {
        constexpr auto head = cc::string_view("transpose(");
        if (!text.starts_with(head) || !text.ends_with(")"))
            return {};
        auto depth = 0;
        for (auto i = head.size() - 1; i < text.size(); ++i)
        {
            depth += text[i] == '(' ? 1 : text[i] == ')' ? -1 : 0;
            if (depth == 0)
                return i == text.size() - 1 ? text.subview({.start = head.size(), .end = text.size() - 1})
                                            : cc::string_view();
        }
        return {};
    }

    [[nodiscard]] static bool is_name(cc::string_view text)
    {
        if (text.empty())
            return false;
        for (auto const c : text)
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                return false;
        return true;
    }

    /// EMIT-174: the member held as pieces that a write to `place` reaches into, other than through one named piece.
    [[nodiscard]] flat_expr_id gathered_by(flat_expr_id place) const
    {
        for (auto id = place; is_valid(id);)
        {
            auto const& x = p.e.at(id);
            if (id != place && p.accesses[index_of(id)].held == held_as::pieces)
                return id;
            if (auto const* const element = x.node.try_as<flat_element>())
            {
                if (is_piece(p, *element))
                    return flat_expr_id::none;
                id = element->object;
            }
            else if (auto const* const member = x.node.try_as<flat_member>())
                id = member->object;
            else
                break;
        }
        return flat_expr_id::none;
    }

    /// EMIT-174: stores `value`, of `type`, into `raw`'s pieces, its elements or its columns, from one evaluation.
    void store_pieces(cc::string_view raw, type_id type, cc::string_view value)
    {
        if (is_word_split(p, type))
            return store_words(raw, 0, type, value);
        auto const is_hlsl_matrix = !is_array(type) && d.language() == builtins::language::hlsl;
        auto name = cc::string(value);
        if (is_hlsl_matrix || !is_name(value))
        {
            // HLSL indexes a matrix by its rows, so its columns are the rows of its transpose
            auto const inner = is_hlsl_matrix ? transposed_inner(value) : cc::string_view();
            name = p.names.mint("scattered");
            auto declaration = cc::string();
            d.write_local(declaration, {.name = name,
                                        .type = type_text(p, d, type),
                                        .value = !is_hlsl_matrix ? cc::string(value)
                                               : !inner.empty()  ? cc::string(inner)
                                                                 : cc::format("transpose({})", value),
                                        .dimensions = array_dimensions(p, type)});
            line(declaration);
        }
        auto const n = is_array(type)              ? i32(p.m.at(type).count)
                     : p.m.name_of(type) == "mat2" ? 2
                     : p.m.name_of(type) == "mat3" ? 3
                                                   : 4;
        auto const element = is_array(type) ? p.m.at(type).element : type_id::none;
        for (auto i = 0; i < n; ++i)
            if (is_array(type) && is_word_split(p, element))
                store_words(raw, i * word_pieces(p, element), element, cc::format("{}[{}]", name, i));
            else
                line(cc::format("{}_{} = {}[{}];", raw, i, name, i));
    }

    /// EMIT-196: a 64-bit value of `type` joined back from the pieces `<raw>_<first>` on, which hold its 32-bit words.
    /// A scalar is one uint2, a two-vector one uint4, and a three- or four-vector two uint4s, the third's tail unused.
    [[nodiscard]] cc::string joined_words(type_id type, cc::string_view raw, i32 first) const
    {
        auto const* const record = p.m.builtin_type_of(type);
        auto const piece = [&](i32 i) { return cc::format("{}_{}", raw, first + i); };
        auto const text = type_text(p, d, type);
        if (d.language() != builtins::language::hlsl)
        {
            if (record->leaf_count <= 2)
                return cc::format("as_type<{}>({})", text, piece(0));
            // the scalar and the two-vector of the same leaf, by the spelling of the vector
            auto const scalar = cc::string_view(text).subview({.offset = 0, .size = isize(text.size()) - 1});
            auto const tail = record->leaf_count == 3 ? cc::format("as_type<{}>({}.xy)", scalar, piece(1))
                                                      : cc::format("as_type<{}2>({})", scalar, piece(1));
            return cc::format("{}(as_type<{}2>({}), {})", text, scalar, piece(0), tail);
        }
        auto const join = [&](cc::string_view words, char low, char high)
        {
            if (record->leaf_kind == check::value_kind::scalar_double)
                return cc::format("asdouble({}.{}, {}.{})", words, low, words, high);
            auto const bits = cc::format("((uint64_t({}.{}) << 32) | uint64_t({}.{}))", words, high, words, low);
            return record->leaf_kind == check::value_kind::scalar_long ? cc::format("int64_t{}", bits) : bits;
        };
        if (record->leaf_count == 1)
            return join(piece(0), 'x', 'y');
        auto result = cc::format("{}(", text);
        for (auto lane = 0; lane < record->leaf_count; ++lane)
        {
            auto const even = lane % 2 == 0;
            result.appendf("{}{}", lane == 0 ? "" : ", ", join(piece(lane / 2), even ? 'x' : 'z', even ? 'y' : 'w'));
        }
        return result + ")";
    }

    /// EMIT-196: stores `value`, a 64-bit value of `type`, into the pieces `<raw>_<first>` on, its 32-bit words low first.
    void store_words(cc::string_view raw, i32 first, type_id type, cc::string_view value)
    {
        auto const* const record = p.m.builtin_type_of(type);
        auto const piece = [&](i32 i) { return cc::format("{}_{}", raw, first + i); };
        if (d.language() != builtins::language::hlsl && record->leaf_count <= 2)
            return line(cc::format("{} = as_type<{}>({});", piece(0), record->leaf_count == 1 ? "uint2" : "uint4", value));
        auto name = cc::string(value);
        if (!is_name(value))
        {
            name = p.names.mint("scattered");
            auto declaration = cc::string();
            d.write_local(declaration, {.name = name, .type = type_text(p, d, type), .value = cc::string(value)});
            line(declaration);
        }
        if (d.language() != builtins::language::hlsl)
        {
            line(cc::format("{} = as_type<uint4>({}.xy);", piece(0), name));
            if (record->leaf_count == 3)
                return line(cc::format("{} = uint4(as_type<uint2>({}.z), 0u, 0u);", piece(1), name));
            return line(cc::format("{} = as_type<uint4>({}.zw);", piece(1), name));
        }
        auto lanes = cc::vector<cc::string>();
        if (record->leaf_count == 1)
            lanes.push_back(name);
        else
            for (auto lane = 0; lane < record->leaf_count; ++lane)
                lanes.push_back(cc::format("{}.{}", name, "xyzw"[lane]));
        auto parts = cc::vector<cc::string>();
        for (auto const& lane : lanes)
        {
            if (record->leaf_kind != check::value_kind::scalar_double)
            {
                // masked, since DXC warns of a constant whose value a narrowing changes
                parts.push_back(cc::format("uint(uint64_t({}) & 0xffffffffULL)", lane));
                parts.push_back(cc::format("uint(uint64_t({}) >> 32)", lane));
                continue;
            }
            // HLSL splits a double only into out parameters
            auto const low = p.names.mint("low");
            auto const high = p.names.mint("high");
            line(cc::format("uint {}, {};", low, high));
            line(cc::format("asuint({}, {}, {});", lane, low, high));
            parts.push_back(low);
            parts.push_back(high);
        }
        // a three-vector's second piece is a uint4 too, its last two words zero
        while (parts.size() > 4 && parts.size() < 8)
            parts.push_back("0u");
        for (auto at = isize(0); at < parts.size(); at += 4)
        {
            auto const count = cc::min(isize(4), parts.size() - at);
            auto text = cc::format("{} = uint{}(", piece(i32(at / 4)), count);
            for (auto k = isize(0); k < count; ++k)
                text.appendf("{}{}", k == 0 ? "" : ", ", parts[at + k]);
            text += ");";
            line(text);
        }
    }

    /// `nonuniform i`, whose own text is `i`; `uniform i` is no such mark, since it is written as the plain index.
    [[nodiscard]] bool is_nonuniform_mark(flat_expr_id id) const
    {
        auto const* const c = p.e.at(id).node.try_as<flat_call>();
        auto const* const record = c != nullptr ? p.m.builtin_function(c->intrinsic) : nullptr;
        return record != nullptr && record->mark == builtins::index_mark::nonuniform;
    }

    [[nodiscard]] bool is_array(check::type_id type) const
    {
        return is_valid(type) && p.m.at(type).kind == check::type_kind::array;
    }

    /// The array `raw` holds as 4-vectors, rebuilt into a local of its own elements, each read through `lanes`.
    /// Every index path down `type`'s array dimensions to its innermost elements, `[0][1]`, in order.
    [[nodiscard]] cc::vector<cc::string> index_paths(type_id type) const
    {
        auto paths = cc::vector<cc::string>();
        paths.push_back({});
        while (is_array(type) && p.m.builtin_type_of(type) == nullptr)
        {
            auto deeper = cc::vector<cc::string>();
            for (auto const& path : paths)
                for (auto i = isize(0); i < isize(p.m.at(type).count); ++i)
                    deeper.push_back(cc::format("{}[{}]", path, i));
            paths = cc::move(deeper);
            type = p.m.at(type).element;
        }
        return paths;
    }

    cc::string narrowed_array(flat_expr const& x, cc::string const& raw, cc::string_view lanes)
    {
        auto const name = p.names.mint("narrowed");
        auto declaration = cc::string();
        d.write_local(
            declaration,
            {.name = name, .type = type_text(p, d, x.type), .dimensions = array_dimensions(p, x.type), .is_mut = true});
        line(declaration);
        // EMIT-168: an element of an array of mat3 is a float4x3, which narrows as one does
        auto const is_matrix = is_mat3(p.m, innermost_of(p.m, x.type));
        for (auto const& at : index_paths(x.type))
            line(is_matrix ? cc::format("{}{} = ((float3x3){}{}{});", name, at, raw, at, lanes)
                           : cc::format("{}{} = {}{}{};", name, at, raw, at, lanes));
        return name;
    }

    /// Stores `value`, an array of 3-vectors, into `raw`, which holds it as 4-vectors, element by element.
    /// `cell` is what reaches a matrix from an element of `raw` (EMIT-168), for an array of mat3.
    void widen_array_into(cc::string_view raw, type_id type, cc::string_view value, cc::string_view cell)
    {
        auto const name = p.names.mint("widened");
        auto declaration = cc::string();
        d.write_local(
            declaration,
            {.name = name, .type = type_text(p, d, type), .value = value, .dimensions = array_dimensions(p, type)});
        line(declaration);
        auto const is_matrix = is_mat3(p.m, innermost_of(p.m, type));
        for (auto const& at : index_paths(type))
            line(is_matrix ? cc::format("{}{}{} = sgl_widen_mat3({}{});", raw, at, cell, name, at)
                           : cc::format("{}{}.xyz = {}{};", raw, at, name, at));
    }

    /// EMIT-173: `text`, the expression `id` as its target holds it, converted back to the value it reads as.
    /// A raw one stays as held: it is a place, or an array indexed in place.
    rendered read_as_value(flat_expr_id id, rendered text)
    {
        auto const& access = p.accesses[index_of(id)];
        if (access.is_raw)
            return text;
        switch (access.held)
        {
        case held_as::itself:
            return text;
        case held_as::widened_mat3:
            return {.text = cc::format("((float3x3){})", text.text)};
        case held_as::packed_tail:
            return {.text = cc::format("{}({})", type_text(p, d, p.e.at(id).type), text.text)};
        case held_as::widened_array:
            return {.text = narrowed_array(p.e.at(id), text.text, access.lanes)};
        case held_as::pieces:
            return {.text = rebuilt_from_pieces(p.e.at(id).type, text.text)};
        case held_as::vector_mat2:
            return {.text = cc::format("sgl_narrow_mat2({})", text.text)};
        }
        return text;
    }

    /// Whether a value of `type` is a struct written with padding fields, which a target writes as memory holds it.
    [[nodiscard]] bool is_padded(type_id type) const
    {
        if (is_builtin_type(p.m, type) || is_array(type) || !is_valid(type) || index_of(type) >= p.struct_of_type.size())
            return false;
        auto const at = p.struct_of_type[index_of(type)];
        return at >= 0 && p.structs[at].memory_size > 0;
    }

    void build_struct(flat_expr const& x, cc::string_view name)
    {
        auto declaration = cc::string();
        auto const dimensions = array_dimensions(p, x.type);
        d.write_local(declaration, {.name = name,
                                    .type = type_text(p, d, x.type),
                                    .dimensions = dimensions,
                                    .is_mut = true,
                                    .is_zeroed = is_padded(x.type)});
        line(declaration);

        auto const arguments = p.e.at(x.node.as<flat_construct>().arguments);
        if (is_array(x.type))
        {
            for (auto i = isize(0); i < arguments.size(); ++i)
                line(cc::format("{}[{}] = {};", name, i, expr(arguments[i]).text));
            return;
        }
        auto const& planned = p.structs[p.struct_of_type[index_of(x.type)]];
        for (auto i = isize(0); i < arguments.size() && i < planned.member_of.size(); ++i)
            if (planned.member_of[i] >= 0 && planned.members[planned.member_of[i]].pieces > 0)
                store_pieces(cc::format("{}.{}", name, planned.members[planned.member_of[i]].name),
                             p.e.at(arguments[i]).type, expr(arguments[i]).text);
            else if (planned.member_of[i] >= 0 && holds_widened_array(p, x.type, i))
                widen_array_into(cc::format("{}.{}", name, planned.members[planned.member_of[i]].name),
                                 p.e.at(arguments[i]).type, expr(arguments[i]).text,
                                 mat3_cell_field(p, p.e.at(arguments[i]).type));
            // EMIT-290: MSL's clip distances are a C array, which takes no `array`, so it is filled a lane at a time
            else if (planned.member_of[i] >= 0 && planned.members[planned.member_of[i]].is_clip_distances
                     && d.language() == builtins::language::msl && is_array(p.e.at(arguments[i]).type))
            {
                auto value = expr(arguments[i]).text;
                if (!is_name(value))
                {
                    auto const held = p.names.mint("clipped");
                    auto declaration = cc::string();
                    d.write_local(declaration, {.name = held,
                                                .type = type_text(p, d, p.e.at(arguments[i]).type),
                                                .value = value,
                                                .dimensions = array_dimensions(p, p.e.at(arguments[i]).type)});
                    line(declaration);
                    value = held;
                }
                for (auto lane = isize(0); lane < isize(p.m.at(p.e.at(arguments[i]).type).count); ++lane)
                    line(cc::format("{}.{}[{}] = {}[{}];", name, planned.members[planned.member_of[i]].name, lane,
                                    value, lane));
            }
            else if (planned.member_of[i] >= 0)
                line(cc::format("{}.{} = {};", name, planned.members[planned.member_of[i]].name,
                                holds_widened_mat3(p, x.type, i)
                                    ? cc::format("sgl_widen_mat3({})", expr(arguments[i]).text)
                                    : expr(arguments[i]).text));
    }

    /// The vector local whose every field, in order, the arguments from `at` on are; none where they are not.
    flat_expr_id spread_vector_at(cc::span<flat_expr_id const> arguments, isize at) const
    {
        auto const* const first = p.e.at(arguments[at]).node.try_as<flat_member>();
        if (first == nullptr || first->is_swizzle() || first->member != 0)
            return flat_expr_id::none;
        auto const* const local = p.e.at(first->object).node.try_as<flat_local_ref>();
        auto const& vector = p.m.at(p.e.at(first->object).type);
        if (local == nullptr || !is_builtin_type(p.m, p.e.at(first->object).type) || !vector.has_swizzles)
            return flat_expr_id::none;
        auto const width = isize(vector.members.count);
        if (width < 2 || at + width > arguments.size())
            return flat_expr_id::none;
        for (auto k = isize(1); k < width; ++k)
        {
            auto const* const m = p.e.at(arguments[at + k]).node.try_as<flat_member>();
            auto const* const ref = m != nullptr ? p.e.at(m->object).node.try_as<flat_local_ref>() : nullptr;
            if (ref == nullptr || m->is_swizzle() || m->member != k || ref->local != local->local)
                return flat_expr_id::none;
        }
        return first->object;
    }

    /// `is_broken` gives every argument a line of its own, which is how a struct built as a statement's value reads.
    rendered construct(flat_expr const& x, bool is_broken)
    {
        if (needs_member_assignment(x))
        {
            // A construction in the middle of an expression: every expression is pure, so building it first changes nothing.
            // a type a target renamed `ray_` takes no second underscore, which C++ reserves
            auto const spelled = cc::string(type_text(p, d, x.type));
            auto type = cc::string_view(spelled);
            while (type.ends_with("_"))
                type = type.subview({.start = 0, .end = type.size() - 1});
            auto name = p.names.mint(is_array(x.type) ? cc::string("array_value") : cc::format("{}_value", type));
            build_struct(x, name);
            return {.text = cc::move(name)};
        }

        // A void argument stands for a field no target declares, and its value is no value to write (EMIT-106).
        auto arguments = cc::vector<flat_expr_id>();
        for (auto const a : p.e.at(x.node.as<flat_construct>().arguments))
            if (p.e.at(a).type != checked_module::void_type)
                arguments.push_back(a);
        // a vector stays on its line: its arguments are short, and `vec3f(0.45, 0.8, -0.4)` is how a shader reads
        auto const is_split = is_broken && arguments.size() > 1 && !is_builtin_type(p.m, x.type);
        auto const is_vector = is_builtin_type(p.m, x.type) && p.m.at(x.type).has_swizzles;
        auto text = cc::string(type_text(p, d, x.type));
        text += "(";
        for (auto i = isize(0), written = isize(0); i < arguments.size(); ++written)
        {
            if (is_split)
            {
                text += written == 0 ? "\n" : ",\n";
                indent(text, depth + 1);
            }
            else if (written != 0)
                text += ", ";
            // `..v` spread every field of a vector local: every target's vector takes the vector whole
            if (auto const whole = is_vector ? spread_vector_at(arguments, i) : flat_expr_id::none; is_valid(whole))
            {
                text += expr(whole).text;
                i += p.m.at(p.m.at(p.e.at(whole).type).members).size();
                continue;
            }
            text += expr(arguments[i]).text;
            ++i;
        }
        if (is_split)
        {
            text += "\n";
            indent(text, depth);
        }
        text += ")";
        return {.text = cc::move(text)};
    }

    /// A value inside a root its target writes as a memory form: a constant block, or a buffer's element.
    struct memory_ref
    {
        memory_form const* form = nullptr;
        /// What reaches the root: the block's global, or `buffer[index]`.
        cc::string root;
        /// Member positions from the root down, as `memory_leaf::path` holds them.
        cc::vector<i32> path;
        type_id type = type_id::none;
        /// EMIT-181: the element of an array leaf this addresses, as text; empty for the leaf itself or any other.
        cc::string index;
    };

    /// Where `id` reads or writes inside a root written as its memory form; nothing for every other expression.
    /// A component of a builtin, `v.x`, is not one: it is read from the rebuilt value, and written by `assign`.
    cc::optional<memory_ref> memory_of(flat_expr_id id)
    {
        auto const& x = p.e.at(id);
        if (auto const* const b = x.node.try_as<flat_binding_member>())
        {
            if (resource_of(p, b->binding, b->member) >= 0 || workgroup_of(p, b->binding, b->member) >= 0)
                return {};
            auto const& block = *block_of(p, b->binding, b->member);
            if (!block.form.has_value())
                return {};
            return memory_ref{.form = &block.form.value(),
                              .root = block.name,
                              .path = {block.block_member_of[b->member]},
                              .type = x.type};
        }
        if (auto const* const element = x.node.try_as<flat_buffer_element>())
        {
            auto const* const buffer = p.e.at(element->buffer).node.try_as<flat_binding_member>();
            auto const found = buffer != nullptr ? resource_of(p, buffer->binding, buffer->member) : -1;
            if (found < 0 || !p.resources[found].element_form.has_value())
                return {};
            return memory_ref{.form = &p.resources[found].element_form.value(),
                              .root = cc::format("{}[{}]", p.resources[found].name, expr(element->index).text),
                              .path = {},
                              .type = x.type};
        }
        if (auto const* const member = x.node.try_as<flat_member>())
        {
            if (is_builtin_type(p.m, p.e.at(member->object).type))
                return {};
            auto inner = memory_of(member->object);
            if (!inner.has_value())
                return {};
            inner.value().path.push_back(member->member);
            inner.value().type = x.type;
            return inner;
        }
        // EMIT-181: an element of a packed array leaf is read and written through the leaf's own field
        if (auto const* const element = x.node.try_as<flat_element>(); element != nullptr && is_builtin_type(p.m, x.type))
        {
            auto inner = memory_of(element->object);
            if (!inner.has_value() || !inner.value().index.empty() || is_builtin_type(p.m, inner.value().type)
                || p.m.at(inner.value().type).kind != type_kind::array)
                return {};
            auto const& leaf = leaf_at(inner.value());
            if (leaf.count == 0)
                return {};
            auto index = expr(element->index).text;
            // a split element names its index once per scalar, so anything but a name or a literal is evaluated once
            if (leaf.is_split && !is_name(index))
            {
                auto const name = p.names.mint("at");
                auto declaration = cc::string();
                d.write_local(
                    declaration,
                    {.name = name, .type = type_text(p, d, p.e.at(element->index).type), .value = cc::move(index)});
                line(declaration);
                index = name;
            }
            inner.value().index = cc::move(index);
            inner.value().type = x.type;
            return inner;
        }
        return {};
    }

    static bool starts_with(cc::span<i32 const> path, cc::span<i32 const> prefix)
    {
        if (path.size() < prefix.size())
            return false;
        for (auto i = isize(0); i < prefix.size(); ++i)
            if (path[i] != prefix[i])
                return false;
        return true;
    }

    memory_leaf const& leaf_at(memory_ref const& r) const
    {
        for (auto const& leaf : r.form->leaves)
            if (leaf.path.size() == r.path.size() && starts_with(leaf.path, r.path))
                return leaf;
        CC_UNREACHABLE("every builtin value of a root is a leaf of its memory form");
    }

    cc::string field_text(memory_ref const& r, memory_leaf const& leaf, isize i) const
    {
        if (r.index.empty())
            return cc::format("{}.{}", r.root, r.form->fields[leaf.fields[i]].name);
        // EMIT-181: every element of a split array is its scalars back to back in one array
        auto const& field = r.form->fields[leaf.fields[0]];
        if (leaf.is_split)
            return cc::format("{}.{}[{} * {} + {}]", r.root, field.name, p.m.builtin_type_of(leaf.type)->leaf_count,
                              r.index, i);
        return cc::format("{}.{}[{}]", r.root, field.name, r.index);
    }

    /// How many fields hold the value `leaf` is, or each element of it: a split array's scalars live in one field.
    [[nodiscard]] isize pieces_of(memory_leaf const& leaf) const
    {
        return leaf.count > 0 && leaf.is_split ? isize(p.m.builtin_type_of(leaf.type)->leaf_count) : leaf.fields.size();
    }

    /// How the scalars of a matrix lie in memory: `count` vectors of `lanes` each, back to back.
    /// They are columns, but for an `affine3`, whose three vectors of four are its rows (CHK-518).
    struct matrix_shape
    {
        i32 count = 0;
        i32 lanes = 0;
        bool is_rows = false;
    };

    [[nodiscard]] static matrix_shape matrix_shape_of(builtins::type_record const& record)
    {
        if (record.leaf_count == 12)
            return {.count = 3, .lanes = 4, .is_rows = true};
        auto const n = record.leaf_count == 16 ? 4 : record.leaf_count == 9 ? 3 : 2;
        return {.count = n, .lanes = n};
    }

    [[nodiscard]] static bool is_matrix_record(builtins::type_record const& record)
    {
        return record.leaf_count > 4 || record.hlsl == "float2x2";
    }

    /// EMIT-181: the whole array a packed array leaf `r` holds, rebuilt into a local element by element.
    cc::string read_packed_array(memory_ref const& r, memory_leaf const& leaf)
    {
        auto const name = p.names.mint("unpacked");
        auto declaration = cc::string();
        d.write_local(
            declaration,
            {.name = name, .type = type_text(p, d, r.type), .dimensions = array_dimensions(p, r.type), .is_mut = true});
        line(declaration);
        for (auto i = 0; i < leaf.count; ++i)
        {
            auto element = r;
            element.index = cc::to_string(i);
            element.type = leaf.type;
            line(cc::format("{}[{}] = {};", name, i, read_memory(element)));
        }
        return name;
    }

    /// The value `r` addresses, rebuilt from the fields that hold it.
    cc::string read_memory(memory_ref const& r)
    {
        auto const type = cc::string(type_text(p, d, r.type));
        // an array's whole-row elements are never split, so its one field is the array itself
        if (!is_builtin_type(p.m, r.type) && p.m.at(r.type).kind == type_kind::array)
        {
            auto const& leaf = leaf_at(r);
            if (leaf.count > 0 && (leaf.is_split || leaf.is_packed))
                return read_packed_array(r, leaf);
            return field_text(r, leaf, 0);
        }
        if (is_builtin_type(p.m, r.type))
        {
            auto const& leaf = leaf_at(r);
            if (leaf.is_widened)
                return cc::format("((float3x3){})", field_text(r, leaf, 0));
            if (leaf.is_packed)
                return cc::format("{}({})", type, field_text(r, leaf, 0));
            if (!leaf.is_split)
                return field_text(r, leaf, 0);
            auto const& record = *p.m.builtin_type_of(r.type);
            auto pieces = cc::vector<cc::string>();
            auto const shape = matrix_shape_of(record);
            if (is_matrix_record(record) && !shape.is_rows && d.language() == builtins::language::hlsl)
            {
                // HLSL fills a matrix row by row from its scalars, and the fields hold it column by column.
                for (auto row = 0; row < shape.lanes; ++row)
                    for (auto column = 0; column < shape.count; ++column)
                        pieces.push_back(field_text(r, leaf, column * shape.lanes + row));
            }
            else if (is_matrix_record(record) && !d.has_struct_constructor())
            {
                // MSL builds a matrix from its columns, not from its scalars, and holds an affine3's rows as columns.
                auto const column_type = cc::string(builtin_spelling(p, shape.lanes == 2   ? "float2"
                                                                        : shape.lanes == 3 ? "float3"
                                                                                           : "float4"));
                for (auto c = 0; c < shape.count; ++c)
                {
                    auto column = cc::format("{}(", column_type);
                    for (auto lane = 0; lane < shape.lanes; ++lane)
                        column.appendf("{}{}", lane == 0 ? "" : ", ", field_text(r, leaf, c * shape.lanes + lane));
                    pieces.push_back(column + ")");
                }
            }
            else
                for (auto i = isize(0); i < pieces_of(leaf); ++i)
                    pieces.push_back(field_text(r, leaf, i));
            auto text = cc::format("{}(", type);
            for (auto i = isize(0); i < pieces.size(); ++i)
                text.appendf("{}{}", i == 0 ? "" : ", ", pieces[i]);
            return text + ")";
        }

        // A struct is its members, each read the same way; a void member is no member of the text (EMIT-106).
        auto text = cc::format("{}{}", type, d.has_struct_constructor() ? "(" : "{");
        auto is_first = true;
        auto const members = p.m.at(p.m.at(r.type).members);
        for (auto i = isize(0); i < members.size(); ++i)
        {
            if (members[i].type == checked_module::void_type)
                continue;
            auto inner = r;
            inner.path.push_back(i32(i));
            inner.type = members[i].type;
            text.appendf("{}{}", is_first ? "" : ", ", read_memory(inner));
            is_first = false;
        }
        return text + (d.has_struct_constructor() ? ")" : "}");
    }

    /// The text of the value at `path` below `value`, a value of the root's type at `from`: its members by their names.
    cc::string member_path_text(cc::string_view value, type_id from, cc::span<i32 const> path) const
    {
        auto text = cc::string(value);
        auto type = from;
        for (auto const step : path)
        {
            auto const& planned = p.structs[p.struct_of_type[index_of(type)]];
            text.appendf(".{}", planned.members[planned.member_of[step]].name);
            type = p.m.at(p.m.at(type).members)[step].type;
        }
        return text;
    }

    /// Stores `value` at `r`, or only its `component` where one is given, piece by piece where the value is split.
    void write_memory(memory_ref const& r, i32 component, cc::string_view value, type_id value_type)
    {
        if (is_builtin_type(p.m, r.type))
        {
            auto const& leaf = leaf_at(r);
            auto const& record = *p.m.builtin_type_of(r.type);
            // EMIT-181: a whole packed array is stored element by element; it is only ever a member of a struct being
            // stored, so `value` already names one evaluation of it
            if (leaf.count > 0 && r.index.empty() && (leaf.is_split || leaf.is_packed))
            {
                for (auto i = 0; i < leaf.count; ++i)
                {
                    auto element = r;
                    element.index = cc::to_string(i);
                    write_memory(element, -1, cc::format("{}[{}]", value, i), r.type);
                }
                return;
            }
            if (leaf.is_widened)
            {
                line(cc::format("{} = sgl_widen_mat3({});", field_text(r, leaf, 0), value));
                return;
            }
            if (!leaf.is_split)
            {
                auto const place = field_text(r, leaf, 0);
                line(component < 0
                         ? cc::format("{} = {};", place, value)
                         : cc::format("{}.{} = {};", place, p.m.at(p.m.at(r.type).members)[component].name, value));
                return;
            }
            if (component >= 0)
            {
                line(cc::format("{} = {};", field_text(r, leaf, component), value));
                return;
            }
            auto const name = p.names.mint("stored");
            auto declaration = cc::string();
            d.write_local(declaration, {.name = name, .type = type_text(p, d, value_type), .value = value});
            line(declaration);
            auto const shape = matrix_shape_of(record);
            for (auto i = 0; i < record.leaf_count; ++i)
            {
                // field i is lane i % lanes of vector i / lanes, and only HLSL indexes a matrix by its row first
                auto const vector = i / shape.lanes;
                auto const lane = i % shape.lanes;
                auto const is_lane_first = d.language() == builtins::language::hlsl && !shape.is_rows;
                auto const piece
                    = is_matrix_record(record)
                        ? cc::format("{}[{}][{}]", name, is_lane_first ? lane : vector, is_lane_first ? vector : lane)
                        : cc::format("{}.{}", name, p.m.at(p.m.at(r.type).members)[i].name);
                line(cc::format("{} = {};", field_text(r, leaf, i), piece));
            }
            return;
        }

        // A struct is stored leaf by leaf from one evaluation of the value.
        auto const name = p.names.mint("stored");
        auto declaration = cc::string();
        d.write_local(declaration, {.name = name, .type = type_text(p, d, value_type), .value = value});
        line(declaration);
        for (auto const& leaf : r.form->leaves)
        {
            if (!starts_with(leaf.path, r.path))
                continue;
            auto inner = r;
            inner.path = leaf.path;
            inner.type = leaf.type;
            auto const below = cc::span<i32 const>(leaf.path).subspan(
                {.offset = r.path.size(), .size = leaf.path.size() - r.path.size()});
            write_memory(inner, -1, member_path_text(name, r.type, below), leaf.type);
        }
    }

    /// The letters of a swizzle of a vector of `type`, `zyx`.
    cc::string letters_text(type_id type, swizzle const& letters) const
    {
        auto const fields = p.m.at(p.m.at(type).members);
        auto text = cc::string();
        for (auto i = 0; i < letters.count; ++i)
            text += fields[letters.fields[i]].name;
        return text;
    }

    /// `v.zy = value;` where the target assigns through a swizzle, and one component at a time from a local that holds
    /// the value where it does not, or where the vector is in a memory form (EMIT-143).
    void assign_swizzle(flat_member const& place, flat_expr_id stored)
    {
        auto const value = expr(stored, true).text;
        auto const object_type = p.e.at(place.object).type;
        auto const memory = memory_of(place.object);
        auto const object = wrapped(expr(place.object), level::primary);
        if (!memory.has_value() && d.assigns_through_swizzles())
            return line(cc::format("{}.{} = {};", object, letters_text(object_type, place.letters), value));

        auto const value_type = p.e.at(stored).type;
        auto const name = p.names.mint("swizzled");
        auto declaration = cc::string();
        d.write_local(declaration, {.name = name, .type = type_text(p, d, value_type), .value = value});
        line(declaration);
        auto const fields = p.m.at(p.m.at(object_type).members);
        auto const components = p.m.at(p.m.at(value_type).members);
        for (auto i = 0; i < place.letters.count; ++i)
        {
            auto const field = place.letters.fields[i];
            auto const component = cc::format("{}.{}", name, components[i].name);
            if (memory.has_value())
                write_memory(memory.value(), field, component, fields[field].type);
            else
                line(cc::format("{}.{} = {};", object, fields[field].name, component));
        }
    }

    /// `place = value;`, through a memory form where the place is in one.
    void assign(flat_assign const& a)
    {
        if (auto const* const member = p.e.at(a.place).node.try_as<flat_member>();
            member != nullptr && member->is_swizzle())
            return assign_swizzle(*member, a.value);
        // EMIT-174: a write into a member held as pieces goes through a local it is gathered in, and back
        if (auto const gathered = gathered_by(a.place); is_valid(gathered) && gathered != gathered_member)
        {
            auto const raw = expr(gathered).text;
            auto const type = p.e.at(gathered).type;
            gathered_name = rebuilt_from_pieces(type, raw, true);
            gathered_member = gathered;
            assign(a);
            gathered_member = flat_expr_id::none;
            return store_pieces(raw, type, gathered_name);
        }
        auto const held = p.accesses[index_of(a.place)].held;
        if (held == held_as::pieces)
        {
            auto const value = expr(a.value, true).text;
            return store_pieces(expr(a.place).text, p.e.at(a.place).type, value);
        }
        if (held == held_as::widened_array)
        {
            auto const value = expr(a.value, true).text;
            return widen_array_into(expr(a.place).text, p.e.at(a.place).type, value, p.accesses[index_of(a.place)].lanes);
        }
        auto value = expr(a.value, true).text;
        if (held == held_as::widened_mat3)
            value = cc::format("sgl_widen_mat3({})", value);
        auto target = memory_of(a.place);
        auto component = -1;
        if (!target.has_value())
            if (auto const* const member = p.e.at(a.place).node.try_as<flat_member>();
                member != nullptr && is_builtin_type(p.m, p.e.at(member->object).type))
            {
                target = memory_of(member->object);
                component = member->member;
            }
        if (target.has_value())
            return write_memory(target.value(), component, value, p.e.at(a.value).type);
        // EMIT-302: a workaround for a DXC bug, docs/bugs-external/dxc-loop-sum-closed-form-emits-i33
        if (needs_dxc_closed_form_workaround(a))
            value = dxc_closed_form_barrier(value, p.e.at(a.place).type);
        line(cc::format("{} = {};", expr(a.place).text, value));
    }

    /// The local a place is, or a member chain stands on; none for a buffer element.
    [[nodiscard]] check::local_id root_local(flat_expr_id place) const
    {
        auto id = place;
        for (auto depth = 0; check::impl::is_known(p.e, id) && depth <= check::impl::k_max_depth; ++depth)
        {
            auto const& x = p.e.at(id);
            if (auto const* const r = x.node.try_as<flat_local_ref>())
                return r->local;
            auto const* const m = x.node.try_as<flat_member>();
            if (m == nullptr)
                break;
            id = m->object;
        }
        return check::local_id::none;
    }

    /// EMIT-302: appends to `loop_varying` the locals `range` writes or declares, at any depth, and each `for`'s index.
    void collect_loop_varying(ast::range_of<flat_stmt_id> range)
    {
        for (auto const id : p.e.at(range))
        {
            auto const& s = p.e.at(id);
            if (auto const* const v = s.node.try_as<flat_var>())
                loop_varying.push_back(v->local);
            else if (auto const* const l = s.node.try_as<flat_let>())
                loop_varying.push_back(l->local);
            else if (auto const* const f = s.node.try_as<flat_for>())
                loop_varying.push_back(f->index);
            else if (auto const* const a = s.node.try_as<flat_assign>())
                if (auto const root = root_local(a->place); check::is_valid(root))
                    loop_varying.push_back(root);
            check::impl::for_each_body_of(p.e, s, [&](ast::range_of<flat_stmt_id> b) { collect_loop_varying(b); });
        }
    }

    /// Whether `id` reads a local some loop around the statement changes.
    [[nodiscard]] bool reads_loop_varying(flat_expr_id id, int depth = 0) const
    {
        if (!check::impl::is_known(p.e, id) || depth > check::impl::k_max_depth)
            return true;
        auto const& x = p.e.at(id);
        if (auto const* const r = x.node.try_as<flat_local_ref>())
        {
            for (auto const local : loop_varying)
                if (local == r->local)
                    return true;
            return false;
        }
        auto result = false;
        check::impl::for_each_operand(
            p.e, x, [&](flat_expr_id operand) { result = result || reads_loop_varying(operand, depth + 1); });
        return result;
    }

    /// The `@operator` a builtin call is, or empty.
    [[nodiscard]] cc::string_view operator_of(flat_call const& c) const
    {
        auto const* const record = p.m.builtin_function(c.intrinsic);
        if (record == nullptr)
            return {};
        auto const signature = cc::string_view(record->signature);
        auto const at = signature.find("@operator(\"");
        if (at < 0)
            return {};
        auto const rest = signature.subview(at + 11);
        auto const end = rest.find('"');
        return end < 0 ? cc::string_view() : rest.subview({.offset = 0, .size = end});
    }

    [[nodiscard]] bool is_scalar_integer(check::type_id type) const
    {
        using check::value_kind;
        auto const* const record = p.m.builtin_type_of(type);
        if (record == nullptr || record->leaf_count != 1)
            return false;
        auto const kind = record->leaf_kind;
        return kind == value_kind::scalar_int || kind == value_kind::scalar_uint || kind == value_kind::scalar_short
            || kind == value_kind::scalar_ushort || kind == value_kind::scalar_long || kind == value_kind::scalar_ulong;
    }

    /// EMIT-302: `id` is a scalar integer built of literals and locals by `+`, `-`, `*`, `<<` and `as` alone, which is
    /// what LLVM's loop analysis can follow; a load, a call or any other operation stops it, and needs no workaround.
    [[nodiscard]] bool is_polynomial(flat_expr_id id, int depth = 0) const
    {
        if (!check::impl::is_known(p.e, id) || depth > check::impl::k_max_depth)
            return false;
        auto const& x = p.e.at(id);
        if (x.node.is<flat_int_literal>() || x.node.is<flat_wide_literal>() || x.node.is<flat_local_ref>())
            return is_scalar_integer(x.type);
        auto const* const c = x.node.try_as<flat_call>();
        if (c == nullptr || c->text >= 0 || !is_scalar_integer(x.type))
            return false;
        auto const op = operator_of(*c);
        if (op != "+" && op != "-" && op != "*" && op != "<<" && op != "as")
            return false;
        for (auto const argument : p.e.at(c->arguments))
            if (!is_polynomial(argument, depth + 1))
                return false;
        return true;
    }

    /// EMIT-302, a workaround for a DXC bug (docs/bugs-external/dxc-loop-sum-closed-form-emits-i33):
    /// `a` adds to or subtracts from a scalar integer local, inside a loop, a polynomial some loop changes.
    /// DXC writes the sum such a loop leaves as a closed form in an integer one bit wider, which DXIL does not have.
    [[nodiscard]] bool needs_dxc_closed_form_workaround(flat_assign const& a) const
    {
        if (p.which != emit::target::hlsl_dx12 || loop_varying.empty())
            return false;
        auto const* const place = p.e.at(a.place).node.try_as<flat_local_ref>();
        if (place == nullptr || !is_scalar_integer(p.e.at(a.place).type))
            return false;
        auto const* const c = p.e.at(a.value).node.try_as<flat_call>();
        if (c == nullptr)
            return false;
        auto const op = operator_of(*c);
        if (op != "+" && op != "-")
            return false;
        auto const arguments = p.e.at(c->arguments);
        if (arguments.size() != 2)
            return false;
        auto const is_place = [&](flat_expr_id id)
        {
            auto const* const r = p.e.at(id).node.try_as<flat_local_ref>();
            return r != nullptr && r->local == place->local;
        };
        auto const step = is_place(arguments[0])              ? arguments[1]
                        : op == "+" && is_place(arguments[1]) ? arguments[0]
                                                              : flat_expr_id::none;
        return check::impl::is_known(p.e, step) && is_polynomial(step) && reads_loop_varying(step);
    }

    /// EMIT-302, the DXC workaround: `value` through `min` with its type's largest value, which changes nothing, and
    /// which LLVM can neither fold nor see through, so DXC keeps the loop.
    [[nodiscard]] cc::string dxc_closed_form_barrier(cc::string_view value, check::type_id type) const
    {
        using check::value_kind;
        auto const kind = p.m.builtin_type_of(type)->leaf_kind;
        auto const largest = kind == value_kind::scalar_int    ? cc::string_view("2147483647")
                           : kind == value_kind::scalar_uint   ? cc::string_view("4294967295u")
                           : kind == value_kind::scalar_short  ? cc::string_view("32767")
                           : kind == value_kind::scalar_ushort ? cc::string_view("65535")
                           : kind == value_kind::scalar_long   ? cc::string_view("9223372036854775807LL")
                                                               : cc::string_view("18446744073709551615ULL");
        return cc::format("min({}, {}({}))", value, type_text(p, d, type), largest);
    }

    /// A body in a target's own text, written ahead of the statement that holds the call, each placeholder the argument
    /// it names, and `$result` a local the text assigns, which is the call's value (CHK-427).
    rendered target_text_call(flat_call const& c, check::type_id type)
    {
        auto const& t = p.m.target_texts[c.text];
        auto arguments = cc::vector<cc::string>();
        for (auto const id : p.e.at(c.arguments))
            arguments.push_back(wrapped(expr(id), level::primary));
        auto result = cc::string();
        if (type != check::checked_module::void_type)
        {
            result = p.names.mint(cc::format("{}_text", p.m.at(c.callee).name));
            auto const type_name = cc::string(type_text(p, d, type));
            auto declaration = cc::string();
            d.write_local(declaration, {.name = result, .type = type_name, .is_mut = true, .is_zeroed = is_padded(type)});
            line(declaration);
        }
        auto text = cc::string(t.pieces[0]);
        for (auto i = isize(0); i < t.slots.size(); ++i)
        {
            text += t.slots[i] < 0 ? cc::string_view(result) : cc::string_view(arguments[t.slots[i]]);
            text += t.pieces[i + 1];
        }
        // EMIT-182: the text's lines name their own lines in its file, and the statement's lines after it theirs again
        auto const marks
            = sources.write_directives && d.has_line_directives() && current != nullptr && !sources.files.empty();
        auto const at = marks ? origins.line_at(t.file, t.offset) : check::source_line();
        if (at.file >= 0)
        {
            unwritten = nullptr;
            write_directive(at);
        }
        // each line of the text a line of its own, indented where the call stands; an empty one keeps the count
        auto start = isize(0);
        for (auto i = isize(0); i < text.size(); ++i)
            if (text[i] == '\n')
            {
                if (i > start)
                    line(cc::string(cc::string_view(text).subview({.offset = start, .size = i - start})));
                else
                {
                    out += "\n";
                    assumed.line += assumed.file >= 0 ? 1 : 0;
                }
                start = i + 1;
            }
        if (start < text.size())
            line(cc::string(cc::string_view(text).subview({.offset = start, .size = text.size() - start})));
        if (at.file >= 0)
            write_directive(origins.origin_of(p.e, *current).at);
        return {.text = cc::move(result)};
    }

    /// EMIT-139: the per-instance hit-group offsets of the acceleration structure `id` names, which sg's metal backend
    /// mirrors slot for slot in the tail of each group's argument buffer: `hit_offsets->groups[group][slot + element]`.
    /// Empty where `id` is no acceleration structure; one is always a member or an element of one, since the checker
    /// refuses an acceleration structure as a value and inlining hands a parameter on as its member.
    cc::string hit_offsets_of(flat_expr_id id)
    {
        if (p.m.at(p.e.at(id).type).kind != type_kind::acceleration_structure)
            return {};
        auto named = id;
        auto element = cc::string();
        if (auto const* const e = p.e.at(id).node.try_as<flat_element>())
        {
            named = e->object;
            element = cc::format(" + {}", wrapped(expr(e->index), level::additive));
        }
        auto const* const member = p.e.at(named).node.try_as<flat_binding_member>();
        auto const found = member != nullptr ? resource_of(p, member->binding, member->member) : -1;
        if (found < 0)
            CC_UNREACHABLE("every acceleration structure a trace names is a member the plan placed, or an element of "
                           "one");
        auto const& r = p.resources[found];
        return cc::format("sgl_ctx.hit_offsets->groups[{}][{}{}].instances", r.group, r.slot, element);
    }

    /// CHK-491: an unbounded array's length on metal, the count sg writes into the array's table.
    cc::string msl_array_length(flat_expr_id array)
    {
        auto const& member = p.e.at(array).node.as<flat_binding_member>();
        auto const found = resource_of(p, member.binding, member.member);
        CC_ASSERT(found >= 0, "an unbounded array whose length is read is a member the plan placed");
        auto const& r = p.resources[found];
        auto parameter = cc::string_view();
        for (auto const& a : p.argument_buffers)
            if (a.group == r.group)
                parameter = a.parameter;
        return cc::format("int({}.{}->count)", parameter, r.name);
    }

    /// EMIT-195: a Metal buffer is a pointer, so its length is the byte length sg writes into its group's `sgl_lengths`,
    /// at its slot, plus the element of a binding array; a `bytes` is counted in bytes, anything else in elements.
    cc::string msl_buffer_length(flat_expr_id buffer, bool is_bytes)
    {
        auto named = buffer;
        auto element = cc::string();
        if (auto const* const e = p.e.at(buffer).node.try_as<flat_element>())
        {
            named = e->object;
            element = cc::format(" + {}", wrapped(expr(e->index), level::additive));
        }
        auto const& member = p.e.at(named).node.as<flat_binding_member>();
        auto const found = resource_of(p, member.binding, member.member);
        CC_ASSERT(found >= 0, "a buffer whose length is read is a member the plan placed");
        auto const& r = p.resources[found];
        auto parameter = cc::string_view();
        for (auto const& a : p.argument_buffers)
            if (a.group == r.group)
                parameter = a.parameter;
        // EMIT-211: an unbounded array's lengths follow its table's entries
        auto const stored
            = r.count == 0 ? cc::format("reinterpret_cast<constant uint*>(&{0}.{1}->entries[{0}.{1}->count])[{2}]",
                                        parameter, r.name, element.empty() ? cc::string_view("0") : element.subview(3))
                           : cc::format("{}.sgl_lengths[{}{}]", parameter, r.slot, element);
        if (is_bytes)
            return stored;
        return cc::format("({} / uint(sizeof({}[0])))", stored, wrapped(expr(buffer), level::primary));
    }

    /// Every call is written from its registry record; nothing here knows one builtin from another.
    rendered call(flat_call const& c, check::type_id type)
    {
        if (c.text >= 0)
            return target_text_call(c, type);
        auto const& record = *p.m.builtin_function(c.intrinsic);
        auto arguments = cc::vector<rendered>();
        for (auto const id : p.e.at(c.arguments))
            arguments.push_back(expr(id));

        auto const& how = record.write;
        auto const is_vulkan = p.which == emit::target::hlsl_vulkan;
        auto const writer = is_vulkan && how.hlsl_vulkan != nullptr     ? how.hlsl_vulkan
                          : how.kind == builtins::spelling_kind::custom ? how.custom
                                                                        : builtins::custom_writer(nullptr);
        if (writer != nullptr)
        {
            auto mint = [&](cc::string_view desired) { return p.names.mint(desired); };
            // the types a helper is given, which a record with one may read too; another's need not be spelled
            auto const types = how.helper != nullptr || writer == how.hlsl_vulkan ? argument_types_of(p, d, c)
                                                                                  : cc::vector<cc::string>();
            auto const offsets = d.language() == builtins::language::msl && !arguments.empty()
                                   ? hit_offsets_of(p.e.at(c.arguments)[0])
                                   : cc::string();
            // EMIT-265: a trace whose hit object is invoked pins its structure in a constant local, which the
            // invocation names, so an index that moves after the trace moves no structure
            if (p.reorders_through_nvapi && record.name.starts_with("trace_hit_ray") && !arguments.empty())
            {
                auto const traced = p.e.at(c.arguments)[0];
                auto is_invoked = false;
                for (auto const& entry : p.invoked_structures)
                    is_invoked = is_invoked || entry.structure == traced;
                if (is_invoked)
                {
                    auto const pinned = p.names.mint("traced_structure");
                    line(cc::format("RaytracingAccelerationStructure {} = {};", pinned, arguments[0].text));
                    arguments[0] = {.text = pinned};
                    pinned_structures.push_back({traced, pinned});
                }
            }
            auto const invoked = p.reorders_through_nvapi && !arguments.empty()
                                   ? invoked_structure_of(p, p.e.at(c.arguments)[0])
                                   : check::flat_expr_id::none;
            auto structure = cc::string();
            for (auto const& [traced, pinned] : pinned_structures)
                if (traced == invoked)
                    structure = pinned;
            auto result = writer({.target = d.language(),
                                  .is_vulkan = is_vulkan,
                                  .reorders_through_nvapi = p.reorders_through_nvapi,
                                  .states_micromaps = p.states_micromaps,
                                  .is_precise = u8(p.float_guarantee) >= u8(check::float_level::precise),
                                  .keeps_narrowing_rounded
                                  = u8(p.float_guarantee) >= u8(check::float_level::precise)
                                 && p.compiled_for.device_features.has(check::feature::float_round_trip_workaround),
                                  .arguments = arguments,
                                  .argument_types = types,
                                  .builtins = *p.m.builtins,
                                  .data = how.data,
                                  .mint = mint,
                                  .result_type = p.m.builtin_type_of(type) != nullptr || record.gives_prelude_struct
                                                   ? type_text(p, d, type)
                                                   : cc::string_view(),
                                  .hit_offsets = offsets,
                                  .is_device_coherent = is_device_coherent,
                                  .invoked_structure = structure,
                                  .is_pixel_stage = p.e.entry_stage == check::stage::pixel,
                                  .native_float_atomics = p.native_float_atomics});
            // the statements its value needs, ahead of the one that holds it
            for (auto const& l : result.lines)
                line(l);
            result.lines.clear();
            return result;
        }
        switch (how.kind)
        {
        case builtins::spelling_kind::infix:
            return builtins::write_infix(how.text, how.binds, cc::move(arguments[0]), cc::move(arguments[1]));
        case builtins::spelling_kind::prefix:
            // parenthesized whenever it is no name: `--x` is a decrement in every C-like target
            return {.text = cc::format("{}{}", how.text, wrapped(cc::move(arguments[0]), level::primary)),
                    .binds = level::unary};
        case builtins::spelling_kind::custom:
            break;
        case builtins::spelling_kind::call:
            break;
        }

        auto text = cc::string(record.called_in(d.language()));
        text += "(";
        for (auto i = isize(0); i < arguments.size(); ++i)
        {
            if (i != 0)
                text += ", ";
            text += arguments[i].text;
        }
        text += ")";
        return {.text = cc::move(text)};
    }

    rendered expr(flat_expr_id id, bool is_broken = false)
    {
        if (id == gathered_member)
            return {.text = gathered_name};
        auto const& x = p.e.at(id);
        if (auto const memory = memory_of(id); memory.has_value())
            return {.text = read_memory(memory.value())};
        // A component of a vector in a memory form is read from the field that holds it, not from the rebuilt vector.
        if (auto const* const member = x.node.try_as<flat_member>(); member != nullptr && !member->is_swizzle())
            if (auto const* const record = p.m.builtin_type_of(p.e.at(member->object).type);
                record != nullptr && record->leaf_count <= 4)
                if (auto const object = memory_of(member->object); object.has_value())
                {
                    auto const& leaf = leaf_at(object.value());
                    auto const component = p.m.at(p.m.at(p.e.at(member->object).type).members)[member->member].name;
                    if (leaf.is_split)
                        return {.text = field_text(object.value(), leaf, member->member)};
                    return {.text = cc::format("{}.{}", field_text(object.value(), leaf, 0), component)};
                }
        auto result = rendered();
        // EMIT-140: a literal of a 16-bit type is a construction of its type, since a bare one is 32 bits in MSL
        auto const* const literal_type = p.m.builtin_type_of(x.type);
        auto const narrow = [&](rendered r)
        {
            // EMIT-190: a double literal is suffixed in HLSL, where a bare one is a float
            if (literal_type != nullptr && literal_type->leaf_kind == value_kind::scalar_double)
                return rendered{.text = r.text + "L", .binds = r.binds};
            if (literal_type == nullptr || !is_16_bit(literal_type->leaf_kind))
                return r;
            return rendered{.text = cc::format("{}({})", literal_type->spelled_in(d.language()), r.text)};
        };
        x.node.visit(
            [&](flat_invalid const&) {},
            [&](flat_literal const& l)
            {
                if (!(l.value - l.value == 0))
                    result = {.text = non_finite_text(
                                  l.value, literal_type != nullptr ? literal_type->leaf_kind : value_kind::scalar_float,
                                  d.language())};
                else
                    result = narrow(
                        {.text = literal_text(
                             l.value, literal_type != nullptr && literal_type->leaf_kind == value_kind::scalar_float),
                         .binds = l.value < 0 ? level::unary : level::primary});
            },
            [&](flat_int_literal const& l)
            {
                auto const is_wrapped = l.value == -2147483647 - 1;
                auto text = l.is_hex && (l.is_unsigned || l.value >= 0)
                              ? cc::format("{:#x}{}", u32(l.value), l.is_unsigned ? "u" : "")
                          : l.is_unsigned ? cc::to_string(u32(l.value)) + "u"
                                          : int_literal_text(l.value);
                result = narrow(
                    {.text = cc::move(text), .binds = l.value < 0 && !is_wrapped ? level::unary : level::primary});
            },
            [&](flat_wide_literal const& l)
            {
                auto const kind = literal_type != nullptr ? literal_type->leaf_kind : value_kind::scalar_long;
                auto const is_negative = kind == value_kind::scalar_long && i64(l.bits) < 0 && l.bits != u64(1) << 63;
                result = {.text = wide_literal_text(l.bits, kind, d.language()),
                          .binds = is_negative ? level::unary : level::primary};
            },
            [&](flat_bool_literal const& l) { result = {.text = l.value ? "true" : "false"}; },
            [&](flat_enum_value const& v)
            { result = {.text = p.enums[p.enum_of_type[index_of(x.type)]].case_names[v.case_index]}; },
            [&](flat_local_ref const& l) { result = {.text = p.locals[index_of(l.local)]}; },
            [&](flat_binding_member const& b)
            {
                // A buffer is a global of its own; every other member is a field of a block, `@inline` or its group's.
                if (auto const found = resource_of(p, b.binding, b.member); found >= 0)
                {
                    auto by_address = p.m.at(p.resources[found].type).kind == type_kind::acceleration_structure
                                        ? d.acceleration_by_address(p, found)
                                        : cc::string();
                    reads_acceleration_by_address = reads_acceleration_by_address || !by_address.empty();
                    result = {.text = by_address.empty() ? p.resources[found].name : cc::move(by_address)};
                    return;
                }
                if (auto const found = workgroup_of(p, b.binding, b.member); found >= 0)
                {
                    result = {.text = p.workgroup[found].name};
                    return;
                }
                auto const& block = *block_of(p, b.binding, b.member);
                result = {.text = cc::format("{}.{}", block.name, block.members[block.block_member_of[b.member]].name)};
                result = read_as_value(id, result);
            },
            [&](flat_file_sampler const& smp) { result = {.text = p.samplers[sampler_of(p, smp.sampler)].name}; },
            // a tree legalized without its bases resolved; `validate` refused a table with no record
            [&](flat_callable_base const& b)
            { result = {.text = int_literal_text(callable_record(p.m, p.numbering, b.table))}; },
            [&](flat_buffer_length const& b)
            {
                auto const is_bytes = p.m.at(p.e.at(b.buffer).type).kind == check::type_kind::bytes;
                // CHK-491: an unbounded binding array's length; dx12 and vulkan read sg's reserved block instead
                if (p.m.at(p.e.at(b.buffer).type).kind == check::type_kind::array)
                {
                    CC_ASSERT(d.language() == builtins::language::msl, "only metal reads an unbounded array's length "
                                                                       "from its table");
                    result = {.text = msl_array_length(b.buffer), .binds = level::primary};
                    return;
                }
                if (d.language() == builtins::language::msl)
                {
                    result = {.text = msl_buffer_length(b.buffer, is_bytes), .binds = level::primary};
                    return;
                }
                if (auto const* const element = p.e.at(b.buffer).node.try_as<flat_element>())
                    result = {.text = d.buffer_length_at(expr(element->object).text, expr(element->index).text,
                                                         is_nonuniform_mark(element->index)),
                              .binds = level::primary};
                else
                    result = {.text = d.buffer_length(expr(b.buffer).text, is_bytes), .binds = level::primary};
            },
            [&](flat_buffer_element const& b)
            {
                auto const buffer = wrapped(expr(b.buffer), level::primary);
                result = {.text = cc::format("{}[{}]", buffer, expr(b.index).text), .binds = level::primary};
            },
            [&](flat_written_word const& w)
            { result = {.text = cc::format("sgl_written[{}]", expr(w.word).text), .binds = level::primary}; },
            [&](flat_element const& a)
            {
                auto const object = wrapped(expr(a.object), level::primary);
                // EMIT-174: a literal index into an array held as pieces names its piece
                if (id != gathered_member && is_valid(a.object) && a.object != gathered_member && is_piece(p, a))
                {
                    result = {.text = cc::format("{}_{}", object, p.e.at(a.index).node.as<flat_int_literal>().value)};
                    return;
                }
                // EMIT-169 and EMIT-172: an element of an array held as 4-vectors is read and written through its lanes
                if (auto const& held = p.accesses[index_of(a.object)]; held.held == held_as::widened_array)
                {
                    // an inner array is still held widened, and only its own elements read through the lanes
                    auto const lanes = is_array(x.type) ? cc::string_view() : held.lanes;
                    result = read_as_value(id, {.text = cc::format("{}[{}]{}", object, expr(a.index).text, lanes),
                                                .binds = level::primary});
                    return;
                }
                auto index = expr(a.index).text;
                // EMIT-121: a marked index into a binding array tells HLSL, and SPIR-V through it, that it may differ
                if (d.language() == builtins::language::hlsl && is_nonuniform_mark(a.index)
                    && p.m.takes_slots(p.e.at(a.object).type))
                    index = cc::format("NonUniformResourceIndex({})", index);
                result = {.text = cc::format("{}[{}]", object, index), .binds = level::primary};
            },
            [&](flat_member const& member)
            {
                auto const object_type = p.e.at(member.object).type;
                auto object = wrapped(expr(member.object), level::primary);
                // EMIT-142: a prelude vector's swizzle is the target's own, spelled alike everywhere
                if (member.is_swizzle())
                {
                    result = {.text = cc::format("{}.{}", object, letters_text(object_type, member.letters))};
                    return;
                }
                // A builtin's fields are spelled alike everywhere: x, y, z, w.
                if (is_builtin_type(p.m, object_type))
                {
                    result
                        = {.text = cc::format("{}.{}", object, p.m.at(p.m.at(object_type).members)[member.member].name)};
                    return;
                }
                auto const& planned = p.structs[p.struct_of_type[index_of(object_type)]];
                result = read_as_value(
                    id, {.text = cc::format("{}.{}", object, planned.members[planned.member_of[member.member]].name)});
            },
            [&](flat_construct const&) { result = construct(x, is_broken); },
            [&](flat_call const& c) { result = call(c, x.type); }, [&](flat_not const& n)
            { result = {.text = cc::format("!{}", wrapped(expr(n.operand), level::primary)), .binds = level::unary}; },
            [&](flat_and const& a)
            {
                result = d.language() == builtins::language::hlsl && is_pure_operand(a.rhs)
                           ? logical_call("and", expr(a.lhs), expr(a.rhs))
                           : logical("&&", level::logical_and, expr(a.lhs), expr(a.rhs));
            },
            [&](flat_or const& o)
            {
                result = d.language() == builtins::language::hlsl && is_pure_operand(o.rhs)
                           ? logical_call("or", expr(o.lhs), expr(o.rhs))
                           : logical("||", level::logical_or, expr(o.lhs), expr(o.rhs));
            },
            // never in a core tree, which is all that reaches a writer
            [&](flat_block const&) {}, [&](flat_by_target const&) {});
        return result;
    }

    void body(ast::range_of<flat_stmt_id> range)
    {
        for (auto const id : p.e.at(range))
            statement(p.e.at(id));
    }

    /// EMIT-296: an `if` with no `else` whose one statement is a `discard`, which the target writes as one statement
    /// where nothing costly may follow it (`discards_kept_branched`).
    [[nodiscard]] bool discards_flat(flat_stmt const& s) const
    {
        auto const at = &s - p.e.stmts.data();
        auto const* const i = s.node.try_as<flat_if>();
        if (!d.has_conditional_discard() || i == nullptr || at < 0 || at >= kept_branched.size() || kept_branched[at])
            return false;
        auto const then_body = p.e.at(i->then_body);
        return p.e.at(i->else_body).empty() && then_body.size() == 1 && p.e.at(then_body[0]).node.is<flat_discard>();
    }

    /// `is_chained` writes `else if` onto the `if` before it.
    void branch(flat_if const& s, bool is_chained)
    {
        if (!is_chained && current != nullptr && discards_flat(*current))
            return line(d.conditional_discard(wrapped(expr(s.condition), level::logical_or)));
        auto const head = condition_text(is_chained ? "else if" : "if", expr(s.condition).text);
        if (is_chained)
            reopen(head);
        else
            open(head);
        body(s.then_body);

        auto const else_body = p.e.at(s.else_body);
        if (else_body.empty())
            return close();
        // `else if` reads better than an `if` nested in an `else`, as long as the condition writes no line of its own
        auto const* const nested = else_body.size() == 1 ? p.e.at(else_body[0]).node.try_as<flat_if>() : nullptr;
        // a discard alone is written whole in the `else`, where the target writes it as one statement (EMIT-296)
        if (nested != nullptr && !writes_lines(nested->condition) && !discards_flat(p.e.at(else_body[0])))
            return branch(*nested, true);
        reopen("else");
        body(s.else_body);
        close();
    }

    /// CHK-414: the target's hint ahead of a loop written `@unroll(false)`.
    void hint_rolled(check::label_id label)
    {
        if (check::is_valid(label) && p.e.labels[index_of(label)].is_rolled && !d.rolled_loop_hint().empty())
            line(d.rolled_loop_hint());
    }

    void loop_while(flat_while const& s)
    {
        hint_rolled(s.label);
        if (!writes_lines(s.condition))
        {
            open(condition_text("while", expr(s.condition).text));
            body(s.body);
            return close();
        }
        // The lines the condition writes must run before every test, so the test moves into the loop.
        open(d.is_c_like() ? "while (true)" : "loop");
        auto const condition = cc::format("!{}", wrapped(expr(s.condition), level::primary));
        open(condition_text("if", condition));
        line("break;");
        close();
        body(s.body);
        close();
    }

    void for_(flat_for const& f)
    {
        if (f.is_inclusive)
            return inclusive_for(f);
        auto const first = expr(f.first).text;
        auto const end = wrapped(expr(f.end), level::additive);
        auto head = cc::string();
        d.write_for_head(head, type_text(p, d, p.e.at(f.index).type), p.locals[index_of(f.index)], first, end);
        hint_rolled(f.label);
        open(head);
        body(f.body);
        close();
    }

    /// EMIT-302: records what a loop's body changes, `index` included, and returns the size to restore after it.
    [[nodiscard]] isize in_loop(ast::range_of<flat_stmt_id> range, check::local_id index)
    {
        auto const before = loop_varying.size();
        if (p.which != emit::target::hlsl_dx12)
            return before;
        if (check::is_valid(index))
            loop_varying.push_back(index);
        collect_loop_varying(range);
        return before;
    }

    /// EVAL-101: `for i in first ..= last` as a do-while, its test on the back edge, where a `continue` reaches it.
    /// HLSL and MSL test the value, then step it only where it was not `last`, so no step passes `last`: DXC and clang
    /// mark a signed step as never wrapping, which then holds for every range, one ending at the largest int among them.
    /// WGSL steps first, as `break if` must end the continuing block, and its i32 wraps by definition.
    void inclusive_for(flat_for const& f)
    {
        auto const index = cc::string_view(p.locals[index_of(f.index)]);
        auto const first = expr(f.first).text;
        auto const last = wrapped(expr(f.end), level::additive);
        // an int's index, or a walk's uint (CHK-415)
        auto const type = type_text(p, d, p.e.at(f.index).type);
        // the plan names each local of a function apart, so the index needs no block of its own
        if (d.is_c_like())
        {
            line(cc::format("{} {} = {};", type, index, first));
            hint_rolled(f.label);
            open("do");
            body(f.body);
            close(cc::format(" while ({} != {} && (++{}, true));", index, last, index));
        }
        else
        {
            line(cc::format("var {}: {} = {};", index, type, first));
            open("loop");
            body(f.body);
            // `break if` ends the continuing block, so the test reads the stepped value back, wrapping as WGSL's i32 does
            open("continuing");
            line(cc::format("{}++;", index));
            line(cc::format("break if {} - 1 == {};", index, last));
            close();
            close();
        }
    }

    void once(flat_once const& s)
    {
        if (d.is_c_like())
        {
            open("do");
            body(s.body);
            return close(" while (false);");
        }
        // WGSL has no `do`: a loop that ends in a `break` runs once, and the `break` is left out where no path reaches it
        open("loop");
        body(s.body);
        auto const statements = p.e.at(s.body);
        auto const ends_in_exit
            = !statements.empty()
           && (p.e.at(statements.back()).node.is<flat_break>() || p.e.at(statements.back()).node.is<flat_return>()
               || p.e.at(statements.back()).node.is<flat_discard>());
        if (!ends_in_exit)
            line("break;");
        close();
    }

    void declare(local_id id, flat_expr_id value, bool is_mut)
    {
        auto const& local = p.e.at(id);
        auto const name = cc::string_view(p.locals[index_of(id)]);
        // EMIT-230: an array of constants that nothing writes is HLSL's `static const`, which no invocation fills
        if (!is_mut && is_valid(value) && d.language() == builtins::language::hlsl && is_array(local.type)
            && p.e.at(value).node.is<flat_construct>() && is_constant_leaf(value))
        {
            line(cc::format("static const {} {}{} = {};", type_text(p, d, local.type), name,
                            array_dimensions(p, local.type), initializer_of(value)));
            return;
        }
        if (is_valid(value) && needs_member_assignment(p.e.at(value)))
        {
            build_struct(p.e.at(value), name);
            return;
        }
        // EMIT-225: SPIR-V forbids loading or storing a hit object, so on vulkan its let is no copy.
        // The let takes the name of the variable its trace filled, which the trace's own lines declare.
        if (p.which == emit::target::hlsl_vulkan && is_valid(value) && p.m.name_of(local.type) == "hit_object")
        {
            p.locals[index_of(id)] = expr(value, true).text;
            return;
        }
        // a value only a local may hold, such as a ray query: declared without an initializer, and never `const`
        auto const* const call = is_valid(value) ? p.e.at(value).node.try_as<flat_call>() : nullptr;
        auto const* const record = call != nullptr ? p.m.builtin_function(call->intrinsic) : nullptr;
        auto const declares_only = record != nullptr && record->declares_only;
        auto const text = is_valid(value) && !declares_only ? expr(value, true).text : cc::string();
        auto declaration = cc::string();
        auto const dimensions = array_dimensions(p, local.type);
        auto const* const type_record = p.m.builtin_type_of(local.type);
        auto const& flags = p.local_flags[index_of(id)];
        // EMIT-184: forcing micromaps to 2 states is a name of Shader Model 6.9 alone, and the template only a hint
        auto const sees_micromaps = p.states_micromaps && d.flags_query_for_micromaps(flags);
        // EMIT-295: WORKAROUND for an NVIDIA D3D12 driver defect, up to driver 610.88: dx12 leaves the skip of
        // boxes (512) to the trace's flags, which state it already, since a raygen that traces after a candidate loop
        // of a query with it in its template loses a value the loop carries out
        // (docs/bugs-external/nvidia-d3d12-ray-query-loop-value-lost); restore it once a fixed driver is out
        auto const templated = !flags.has_value()                 ? 0u
                             : p.which == emit::target::hlsl_dx12 ? flags.value() & ~512u
                                                                  : flags.value();
        auto type = declares_only && d.language() == builtins::language::hlsl && type_record != nullptr
                         && type_record->hlsl_flagged != nullptr && flags.has_value()
                      ? type_record->hlsl_flagged(sees_micromaps ? templated : templated & ~1024u)
                      : cc::string(type_text(p, d, local.type));
        // EMIT-184: a query of an entry point that states opacity micromaps sees them, which HLSL asks of each query
        if (declares_only && type_record != nullptr && type_record->hlsl_flagged != nullptr
            && d.language() == builtins::language::hlsl && sees_micromaps && type.ends_with(">"))
            type = cc::format("{}, RAYQUERY_FLAG_ALLOW_OPACITY_MICROMAPS>",
                              type.subview({.offset = 0, .size = type.size() - 1}));
        d.write_local(declaration, {.name = name,
                                    .type = type,
                                    .value = text,
                                    .dimensions = dimensions,
                                    .is_mut = is_mut || declares_only,
                                    .is_zeroed = text.empty() && (is_padded(local.type) || local.is_zeroed)});
        line(declaration);
    }

    /// True when the arm's last statement already leaves the switch, so the C-like targets need no `break` of their own.
    [[nodiscard]] bool ends_in_exit(ast::range_of<flat_stmt_id> range) const
    {
        auto const statements = p.e.at(range);
        if (statements.empty())
            return false;
        auto const& last = p.e.at(statements.back());
        return last.node.is<flat_break>() || last.node.is<flat_return>() || last.node.is<flat_continue>()
            || last.node.is<flat_discard>();
    }

    /// One arm: its labels, its body, and the `break` that stops the C-like targets falling into the next one.
    void arm(cc::span<flat_expr_id const> patterns, ast::range_of<flat_stmt_id> range)
    {
        if (d.is_c_like())
        {
            for (auto const pattern : patterns)
                line(cc::format("case {}:", expr(pattern).text));
            if (patterns.empty())
                line("default:");
            // C++ lets no label jump past a local's initialization, so MSL scopes each arm's locals in braces
            auto const is_scoped = d.language() == builtins::language::msl;
            if (is_scoped)
                line("{");
            ++depth;
            body(range);
            if (!ends_in_exit(range))
                line("break;");
            --depth;
            if (is_scoped)
                line("}");
            return;
        }
        auto labels = cc::string();
        for (auto const pattern : patterns)
        {
            if (!labels.empty())
                labels += ", ";
            labels += expr(pattern).text;
        }
        open(patterns.empty() ? cc::string("default:") : cc::format("case {}:", labels));
        body(range);
        close();
    }

    void switch_(flat_switch const& s)
    {
        open(condition_text("switch", expr(s.scrutinee).text));
        for (auto const& a : p.e.at(s.arms))
            arm(p.e.at(a.patterns), a.body);
        arm({}, s.default_body);
        close();
    }

    void statement(flat_stmt const& s)
    {
        auto const* const outer = current;
        current = &s;
        unwritten = &s;
        statement_node(s);
        current = outer;
    }

    void statement_node(flat_stmt const& s)
    {
        s.node.visit(
            [&](flat_let const& let) { declare(let.local, let.value, p.e.at(let.local).is_mut); },
            [&](flat_var const& var) { declare(var.local, var.value, true); }, [&](flat_assign const& a) { assign(a); },
            // `validate` refuses a tree that holds one
            [&](flat_print const&) {}, //
            [&](flat_eval const& v)
            {
                // an atomic HLSL writes as statements alone has nothing left to evaluate, nor has a target's own text
                auto const* const evaluated = p.e.at(v.value).node.try_as<flat_call>();
                auto const value = expr(v.value);
                if (is_hlsl_atomic(v.value) || (evaluated != nullptr && evaluated->text >= 0))
                    return;
                // and one written as statements alone, as MSL's ulong min and max are (EMIT-218), left no text
                if (value.text.empty())
                {
                    fence_after(v.value);
                    return;
                }
                // A call that gives nothing is a statement as it stands, in every target.
                auto text = cc::string();
                if (p.e.at(v.value).type == checked_module::void_type)
                    text = cc::format("{};", value.text);
                // a dropped value with no effect, `let _ = n * 2` or a pure call's, which DXC refuses as unused; a call
                // with an effect stays a statement, since DXC drops a void cast of what it takes as pure
                else if (d.language() == builtins::language::hlsl
                         && (evaluated == nullptr || evaluated->callee == symbol_id::none
                             || p.m.at(evaluated->callee).info < 0
                             || p.m.functions[p.m.at(evaluated->callee).info].is_pure))
                    text = cc::format("(void)({});", value.text);
                else
                    d.write_eval(text, value.text);
                line(text);
                fence_after(v.value);
            },
            [&](flat_if const& i) { branch(i, false); },
            // none of the three is in a core tree
            [&](flat_block const&) {}, //
            [&](flat_leave const&) {}, //
            [&](flat_case const&) {},
            [&](flat_loop const& l)
            {
                auto const varying = in_loop(l.body, check::local_id::none);
                hint_rolled(l.label);
                open(d.is_c_like() ? "while (true)" : "loop");
                body(l.body);
                close();
                loop_varying.resize_down_to(varying);
            },
            [&](flat_while const& w)
            {
                auto const varying = in_loop(w.body, check::local_id::none);
                loop_while(w);
                loop_varying.resize_down_to(varying);
            },
            [&](flat_for const& f)
            {
                auto const varying = in_loop(f.body, f.index);
                for_(f);
                loop_varying.resize_down_to(varying);
            },
            [&](flat_continue const&) { line("continue;"); },                                                //
            [&](flat_discard const&) { line(d.discard_statement()); }, [&](flat_once const& o) { once(o); }, //
            [&](flat_break const&) { line("break;"); },                                                      //
            [&](flat_switch const& sw) { switch_(sw); },
            // a core tree holds none, and the plan refuses one that is not core (EMIT-66)
            [&](flat_check const&) {},
            [&](flat_return const& r)
            {
                // A void result was erased by LEGAL-52, and a compute entry point has none either.
                if (!is_valid(r.value))
                {
                    line("return;");
                    return;
                }
                // EMIT-139: metal's any hit is a traversal function that answers whether it accepts, and writes the
                // payload back into the ray data it copied it from
                auto const is_msl = d.language() == builtins::language::msl;
                auto const write_back = [&]
                {
                    if (is_msl && check::is_valid(p.e.input))
                        line(cc::format("*reinterpret_cast<ray_data {}*>(sgl_data.payload) = {};",
                                        type_text(p, d, p.e.input), p.locals[0]));
                };
                if (is_msl && p.e.entry_stage == check::stage::any_hit)
                {
                    auto const decision = p.names.mint("decision");
                    line(cc::format("const int {} = {};", decision, expr(r.value, true).text));
                    write_back();
                    line(cc::format("return {{{0} != 1, {0} != 2}};", decision));
                    return;
                }
                if (is_msl && p.e.entry_stage == check::stage::intersection)
                {
                    auto const type = p.e.at(r.value).type;
                    auto const reported = p.names.mint("reported");
                    line(cc::format("const {} {} = {};", type_text(p, d, type), reported, expr(r.value, true).text));
                    write_back();
                    line(cc::format("if ({}.{})", reported, member_of(type, "is_hit")));
                    line("{");
                    line(cc::format("    *reinterpret_cast<ray_data {}*>(sgl_data.attributes) = {}.{};",
                                    type_text(p, d, p.m.at(type).element), reported, member_of(type, "attributes")));
                    auto const continues = check::is_valid(p.e.ends_search)
                                             ? cc::format("!{}", p.locals[index_of(p.e.ends_search)])
                                             : cc::string("true");
                    line(cc::format("    return {{true, {}.{}, {}}};", reported, member_of(type, "t"), continues));
                    line("}");
                    line("return {false, 0.0f, true};");
                    return;
                }
                // EMIT-136: an any hit's decision is the target's call that ends the stage, and a plain return
                // accepts the candidate
                if (p.e.entry_stage == check::stage::any_hit)
                {
                    auto const decision = p.names.mint("decision");
                    line(cc::format("const int {} = {};", decision, expr(r.value, true).text));
                    line(cc::format("if ({} == 1)", decision));
                    line("    IgnoreHit();");
                    line(cc::format("if ({} == 2)", decision));
                    line("    AcceptHitAndEndSearch();");
                    line("return;");
                    return;
                }
                // EMIT-137: an intersection's report is the target's call, made where it hits
                if (p.e.entry_stage == check::stage::intersection)
                {
                    auto const type = p.e.at(r.value).type;
                    auto const reported = p.names.mint("reported");
                    line(cc::format("const {} {} = {};", type_text(p, d, type), reported, expr(r.value, true).text));
                    line(cc::format("if ({}.{})", reported, member_of(type, "is_hit")));
                    line(cc::format("    ReportHit({0}.{1}, 0, {0}.{2});", reported, member_of(type, "t"),
                                    member_of(type, "attributes")));
                    line("return;");
                    return;
                }
                auto const& value = p.e.at(r.value);
                if (needs_member_assignment(value))
                {
                    auto const name = p.names.mint("result");
                    build_struct(value, name);
                    line(cc::format("return {};", name));
                    return;
                }
                line(cc::format("return {};", expr(r.value, true).text));
            });
    }
};

/// The shadow of LEGAL-69: a bit per scalar of workgroup memory, `words` words of it.
cc::string written_shadow_declaration(builtins::language language, i32 words)
{
    switch (language)
    {
    case builtins::language::hlsl:
        return cc::format("groupshared uint sgl_written[{}];", words);
    case builtins::language::wgsl:
        return cc::format("var<workgroup> sgl_written: array<atomic<u32>, {}>;", words);
    case builtins::language::msl:
        return cc::format("threadgroup atomic_uint sgl_written[{}];", words);
    }
    return {};
}
} // namespace

void sgl::emit::impl::write_enum_constants(cc::string& out, plan const& p, dialect const& d)
{
    for (auto const& e : p.enums)
    {
        auto const cases = p.m.at(p.m.at(e.type).cases);
        for (auto i = isize(0); i < cases.size(); ++i)
            d.write_enum_constant(out, e.case_names[i], cases[i].value);
        if (!cases.empty())
            out += "\n";
    }
}

void sgl::emit::impl::write_buffers(cc::string& out, plan const& p, dialect const& d)
{
    // `p.resources` is in group then slot order, so one binding's resources are one run.
    auto first = isize(0);
    for (auto const id : p.e.bindings)
    {
        auto last = first;
        while (last < p.resources.size() && p.resources[last].binding == id)
            ++last;
        // the `@inline` block takes no group, and its target declares it apart from them
        auto blocks = blocks_of(p, id);
        if (!blocks.empty() && blocks[0].group < 0)
            blocks = {};
        if (!blocks.empty() || last > first)
            d.write_group(out, p, blocks,
                          cc::span<planned_resource const>(p.resources).subspan({.offset = first, .size = last - first}));
        first = last;
    }
    // legalize's own bindings stand behind every group's, and a target declares each like any other resource
    if (first < p.resources.size())
        d.write_group(
            out, p, {},
            cc::span<planned_resource const>(p.resources).subspan({.offset = first, .size = p.resources.size() - first}));
    for (auto const& block : p.group_blocks)
        if (block.is_reserved)
            d.write_group(out, p, cc::span<planned_constants const>(&block, 1), {});
    for (auto const& s : p.samplers)
        d.write_file_sampler(out, p, s);
    if (!p.samplers.empty())
        out += "\n";
}

cc::string_view sgl::emit::impl::type_text(plan const& p, dialect const& d, check::type_id type)
{
    // what a pixel stage that writes images alone returns, which HLSL and MSL spell as C does (CHK-418)
    if (type == check::checked_module::void_type)
        return "void";
    if (auto const* const record = p.m.builtin_type_of(type))
        return p.reorders_through_nvapi && !record->hlsl_nvapi.empty() ? cc::string_view(record->hlsl_nvapi)
             : p.which == emit::target::hlsl_vulkan && !record->hlsl_vulkan.empty()
                 ? cc::string_view(record->hlsl_vulkan)
                 : record->spelled_in(d.language());
    // An enum is its cases' `int` on every target (EVAL-64); the constants of EMIT-76 are what its values read as.
    if (is_valid(type) && p.m.at(type).kind == check::type_kind::enumeration && p.m.builtins != nullptr)
    {
        auto const id = p.m.builtins->find_type(builtins::k_int);
        if (p.m.builtins->is_known(id))
            return p.m.builtins->at(id).spelled_in(d.language());
    }
    if (is_valid(type) && p.m.at(type).kind == check::type_kind::array)
        return p.array_texts[p.array_of_type[index_of(type)]];
    if (is_valid(type) && p.m.at(type).kind == check::type_kind::atomic)
        return atomic_text(p, type);
    // CHK-432: a text type is spelled as its compile's branch says
    for (auto const& t : p.e.text_types)
        if (t.type == type)
            return t.spelling;
    return p.structs[p.struct_of_type[index_of(type)]].name;
}


cc::vector<cc::string> sgl::emit::impl::argument_types_of(plan const& p, dialect const& d, check::flat_call const& c)
{
    auto types = cc::vector<cc::string>();
    for (auto const argument : p.e.at(c.arguments))
    {
        auto const type = p.e.at(argument).type;
        types.push_back(check::is_resource(p.m.at(type).kind) ? d.resource_text(p, type)
                                                              : cc::string(type_text(p, d, type)));
    }
    return types;
}

void sgl::emit::impl::write_helpers(cc::string& out, plan const& p, dialect const& d)
{
    // CHK-428: the preambles of each file whose bodies in a target's text the entry point writes, once, in the order
    // first needed
    auto const language = d.language() == builtins::language::hlsl ? check::shading_language::hlsl
                        : d.language() == builtins::language::wgsl ? check::shading_language::wgsl
                                                                   : check::shading_language::msl;
    auto text_files = cc::vector<i32>();
    for (auto const& x : p.e.exprs)
        if (auto const* const call = x.node.try_as<check::flat_call>(); call != nullptr && call->text >= 0)
            if (auto const file = p.m.target_texts[call->text].file; !text_files.values().contains(file))
                text_files.push_back(file);
    for (auto const file : text_files)
        for (auto const& preamble : p.m.target_preambles)
            if (preamble.file == file && preamble.language == language
                && check::condition_holds(preamble.condition, p.compiled_for))
                out.appendf("{}\n", preamble.text);

    // EMIT-102: each helper the entry point's builtin calls need, once, in the order first needed.
    auto written = cc::vector<cc::string>();
    for (auto const& x : p.e.exprs)
    {
        auto const* const call = x.node.try_as<check::flat_call>();
        auto const* const record = call != nullptr ? p.m.builtin_function(call->intrinsic) : nullptr;
        if (record == nullptr || record->write.helper == nullptr)
            continue;
        auto const types = argument_types_of(p, d, *call);
        auto text = record->write.helper({.target = d.language(),
                                          .is_vulkan = p.which == emit::target::hlsl_vulkan,
                                          .is_precise = u8(p.float_guarantee) >= u8(check::float_level::precise),
                                          .argument_types = types,
                                          .data = record->write.data});
        auto is_known = text.empty();
        for (auto const& w : written)
            is_known = is_known || w == text;
        if (!is_known)
            written.push_back(cc::move(text));
    }
    // EMIT-287: WGSL gives a non-finite value through a `let`, once per bit pattern
    if (d.language() == builtins::language::wgsl)
        for (auto const& x : p.e.exprs)
            if (auto const* const literal = x.node.try_as<check::flat_literal>();
                literal != nullptr && !(literal->value - literal->value == 0))
            {
                auto const* const type = p.m.builtin_type_of(x.type);
                auto const kind = type != nullptr ? type->leaf_kind : value_kind::scalar_float;
                auto const bits = non_finite_bits(literal->value, kind);
                auto const is_half = kind == value_kind::scalar_half;
                auto text
                    = cc::format("fn {}() -> {} {{\n    let bits = {:#x}u;\n    return bitcast<{}>(bits){};\n}}\n",
                                 wgsl_non_finite_name(bits, kind), is_half ? "f16" : "f32", bits,
                                 is_half ? "vec2<f16>" : "f32", is_half ? ".x" : "");
                auto is_known = false;
                for (auto const& w : written)
                    is_known = is_known || w == text;
                if (!is_known)
                    written.push_back(cc::move(text));
            }
    // CHK-460: a length the target reads through a helper, once per buffer
    for (auto const& x : p.e.exprs)
    {
        auto const* const length = x.node.try_as<check::flat_buffer_length>();
        if (length == nullptr)
            continue;
        auto const* const element = p.e.at(length->buffer).node.try_as<check::flat_element>();
        auto const named = element != nullptr ? element->object : length->buffer;
        auto const* const member = p.e.at(named).node.try_as<check::flat_binding_member>();
        auto const found = member != nullptr ? resource_of(p, member->binding, member->member) : -1;
        if (found < 0)
            continue;
        auto const is_bytes = p.m.at(p.e.at(length->buffer).type).kind == check::type_kind::bytes;
        auto const* const call = element != nullptr ? p.e.at(element->index).node.try_as<check::flat_call>() : nullptr;
        auto const* const mark = call != nullptr ? p.m.builtin_function(call->intrinsic) : nullptr;
        auto const is_nonuniform = mark != nullptr && mark->mark == builtins::index_mark::nonuniform;
        auto text = element != nullptr
                      ? d.buffer_length_at_helper(
                            p.resources[found].name, is_nonuniform, is_bytes, p.resources[found].count,
                            p.e.entry_stage == check::stage::compute || p.e.entry_stage == check::stage::pixel,
                            p.compiled_for.device_features.has(check::feature::nonuniform_length_workaround))
                      : d.buffer_length_helper(p.resources[found].name, is_bytes);
        auto is_known = text.empty();
        for (auto const& w : written)
            is_known = is_known || w == text;
        if (!is_known)
            written.push_back(cc::move(text));
    }
    for (auto const& w : written)
        out.appendf("{}\n", w);
}

sgl::emit::impl::written_text sgl::emit::impl::write_text(plan& p, dialect const& d, options const& sources)
{
    auto w
        = writer{.p = p, .d = d, .sources = sources, .origins = {.m = p.m, .files = sources.files, .names = sources.names}};
    for (auto const& r : p.resources)
        w.is_device_coherent = w.is_device_coherent || r.is_coherent;
    if (d.has_conditional_discard())
        w.kept_branched = discards_kept_branched(p.m, p.e);
    if (d.fences_image_stores())
        for (auto const& x : p.e.exprs)
            if (auto const* const b = w.image_loaded_by(x))
                w.fenced_images.push_back(*b);
    w.out.appendf("// SGL {} entry point '{}', written as {}.\n", check::stage_name(p.e.entry_stage), p.entry_name,
                  d.description());
    w.out += "// Generated: the SGL source is what to edit.\n\n";
    d.write_declarations(w.out, p);
    for (auto const& x : p.e.exprs)
        if (auto const* const call = x.node.try_as<flat_call>())
            if (auto const* const record = p.m.builtin_function(call->intrinsic);
                record != nullptr && record->name == "acceleration_pool_load")
            {
                d.write_acceleration_pool(w.out);
                break;
            }
    if (p.e.written_words > 0 && !d.declares_workgroup_in_function())
        w.out.appendf("{}\n\n", written_shadow_declaration(d.language(), p.e.written_words));
    write_helpers(w.out, p, d);
    d.write_function_head(w.out, p);
    if (d.declares_workgroup_in_function())
    {
        for (auto const& memory : p.workgroup)
        {
            auto declaration = cc::string();
            d.write_workgroup(declaration, memory, p);
            w.line(declaration);
        }
        if (p.e.written_words > 0)
            w.line(written_shadow_declaration(d.language(), p.e.written_words));
    }
    for (auto const id : p.e.at(p.e.body))
        w.statement(p.e.at(id));
    // EMIT-117: HLSL's discard goes on as a helper rather than ending the function, so a path that discards reaches
    // its end; a return there, which only such a path reaches past all its work, is what DXC asks of a function with
    // a value
    if (d.language() == builtins::language::hlsl && check::is_valid(p.e.result)
        && p.e.result != check::checked_module::void_type)
    {
        auto const body = p.e.at(p.e.body);
        auto discards = false;
        for (auto const& st : p.e.stmts)
            discards = discards || st.node.is<check::flat_discard>();
        if (discards && (body.empty() || !p.e.at(body[body.size() - 1]).node.is<check::flat_return>()))
            w.line(cc::format("return ({})0;", type_text(p, d, p.e.result)));
    }
    w.out += "}\n";
    d.write_function_tail(w.out, p);
    return {.text = cc::move(w.out),
            .lines = cc::move(w.lines),
            .reads_acceleration_by_address = w.reads_acceleration_by_address};
}

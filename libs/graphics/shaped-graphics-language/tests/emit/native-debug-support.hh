#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string_view.hh>

// Reading SGL's native debug info (EMIT-257, EMIT-267) out of a SPIR-V module or a DXBC container, for its tests.

namespace sgl_test::native
{
using namespace cc::primitive_defines;

struct debug_variables;

constexpr u32 k_op_undef = 1;
constexpr u32 k_op_source_continued = 2;
constexpr u32 k_op_source = 3;
constexpr u32 k_op_string = 7;
constexpr u32 k_op_line = 8;
constexpr u32 k_op_ext_inst_import = 11;
constexpr u32 k_op_ext_inst = 12;
constexpr u32 k_op_type_int = 21;
constexpr u32 k_op_constant = 43;
constexpr u32 k_op_no_line = 317;
constexpr u32 k_op_fmul = 133;

[[nodiscard]] inline bool is_debug_line(u32 opcode)
{
    return opcode == k_op_source_continued || opcode == k_op_source || opcode == k_op_string || opcode == k_op_line
        || opcode == k_op_no_line;
}

/// The id of the module's `NonSemantic.Shader.DebugInfo.100` import, or 0.
[[nodiscard]] inline u32 debug_set_of(cc::span<u32 const> words)
{
    for (auto at = isize(5); at < words.size();)
    {
        auto const count = isize(words[at] >> 16);
        if (count == 0)
            break;
        if ((words[at] & 0xffffu) == k_op_ext_inst_import
            && cc::string_view(reinterpret_cast<char const*>(&words[at + 2])).starts_with("NonSemantic.Shader.DebugInfo"))
            return words[at + 1];
        at += count;
    }
    return 0;
}

/// The module's instructions after its header, with the debug ones left out.
/// The debug info's ids come after every other (EMIT-267), so what takes an id from its import on is the debug info's:
/// its constants, and the `OpUndef` of each part a `DebugValue` states optimized out.
[[nodiscard]] inline cc::vector<u32> without_lines(cc::span<u32 const> words)
{
    auto const set = debug_set_of(words);
    auto const is_debug_info = [&](isize at)
    {
        auto const opcode = words[at] & 0xffffu;
        if (set == 0)
            return false;
        if (opcode == k_op_ext_inst_import || opcode == k_op_type_int)
            return words[at + 1] >= set;
        return (opcode == k_op_ext_inst || opcode == k_op_constant || opcode == k_op_undef) && words[at + 2] >= set;
    };
    auto kept = cc::vector<u32>();
    for (auto at = isize(5); at < words.size();)
    {
        auto const count = isize(words[at] >> 16);
        if (count == 0)
            break;
        if (!is_debug_line(words[at] & 0xffffu) && !is_debug_info(at))
            for (auto k = isize(0); k < count && at + k < words.size(); ++k)
                kept.push_back(words[at + k]);
        at += count;
    }
    return kept;
}

/// A DXBC container's part `name`, or nothing.
[[nodiscard]] inline cc::vector<byte> part_of(cc::span<byte const> container, cc::string_view name)
{
    auto const u32_at = [&](isize at)
    {
        return u32(container[at]) | u32(container[at + 1]) << 8 | u32(container[at + 2]) << 16
             | u32(container[at + 3]) << 24;
    };
    if (container.size() < 32)
        return {};
    auto const count = u32_at(28);
    for (auto k = u32(0); k < count; ++k)
    {
        auto const at = isize(u32_at(32 + 4 * isize(k)));
        auto const is_it = container[at] == byte(name[0]) && container[at + 1] == byte(name[1])
                        && container[at + 2] == byte(name[2]) && container[at + 3] == byte(name[3]);
        if (is_it)
            return cc::vector<byte>::create_copy_of(container.subspan({.offset = at + 8, .size = isize(u32_at(at + 4))}));
    }
    return {};
}

template <class T>
[[nodiscard]] bool same(cc::span<T const> a, cc::span<T const> b)
{
    if (a.size() != b.size())
        return false;
    for (auto i = isize(0); i < a.size(); ++i)
        if (a[i] != b[i])
            return false;
    return true;
}


// NonSemantic.Shader.DebugInfo.100's instructions
constexpr u32 k_debug_function = 20;
constexpr u32 k_debug_local_variable = 26;
constexpr u32 k_debug_declare = 28;
constexpr u32 k_debug_value = 29;

} // namespace sgl_test::native

/// The variables a module's debug info describes, each with the function it is scoped in, and what states each.
struct sgl_test::native::debug_variables
{
    struct variable
    {
        u32 id = 0;
        cc::string_view name;
        /// The `DebugFunction` or `DebugLexicalBlock` it is scoped in.
        u32 scope = 0;
    };
    struct statement
    {
        u32 variable = 0;
        bool is_declare = false;
        /// Past the value: the indexes down to the part of the variable it gives.
        u32 indexes = 0;
        /// The id of the value it states, and of its first index's constant where it has one.
        u32 value = 0;
        u32 first_index = 0;
    };
    cc::vector<variable> variables;
    cc::vector<statement> statements;
    /// The `DebugFunction`s, each its id and its name.
    cc::vector<variable> functions;

    [[nodiscard]] variable const* named(cc::string_view name) const
    {
        for (auto const& v : variables)
            if (v.name == name)
                return &v;
        return nullptr;
    }
    [[nodiscard]] u32 function_named(cc::string_view name) const
    {
        for (auto const& f : functions)
            if (f.name == name)
                return f.id;
        return 0;
    }
    /// How many `DebugValue`s, or `DebugDeclare`s where `declares`, state the variable `name`.
    [[nodiscard]] isize statements_of(cc::string_view name, bool declares = false) const
    {
        auto const* const v = named(name);
        auto count = isize(0);
        for (auto const& s : statements)
            count += v != nullptr && s.variable == v->id && s.is_declare == declares ? 1 : 0;
        return count;
    }
};

namespace sgl_test::native
{
[[nodiscard]] inline debug_variables debug_variables_of(cc::span<u32 const> words)
{
    auto result = debug_variables();
    auto const set = debug_set_of(words);
    if (set == 0)
        return result;
    struct named_string
    {
        u32 id;
        cc::string_view text;
    };
    auto strings = cc::vector<named_string>();
    auto const text_of = [&](u32 id)
    {
        for (auto const& s : strings)
            if (s.id == id)
                return s.text;
        return cc::string_view();
    };
    for (auto at = isize(5); at < words.size();)
    {
        auto const count = isize(words[at] >> 16);
        if (count == 0)
            break;
        auto const opcode = words[at] & 0xffffu;
        if (opcode == k_op_string)
            strings.push_back({words[at + 1], cc::string_view(reinterpret_cast<char const*>(&words[at + 2]))});
        if (opcode == k_op_ext_inst && words[at + 3] == set)
        {
            auto const instruction = words[at + 4];
            // DebugLocalVariable: name, type, source, line, column, scope
            if (instruction == k_debug_local_variable)
                result.variables.push_back({.id = words[at + 2], .name = text_of(words[at + 5]), .scope = words[at + 10]});
            if (instruction == k_debug_function)
                result.functions.push_back({.id = words[at + 2], .name = text_of(words[at + 5])});
            // DebugValue and DebugDeclare: variable, value, expression, indexes
            if (instruction == k_debug_value || instruction == k_debug_declare)
                result.statements.push_back({.variable = words[at + 5],
                                             .is_declare = instruction == k_debug_declare,
                                             .indexes = u32(count - 8),
                                             .value = words[at + 6],
                                             .first_index = count > 8 ? words[at + 8] : 0u});
        }
        at += count;
    }
    return result;
}

/// The first index of each `DebugValue` that states a part of variable `name` optimized out, as an `OpUndef`, in the
/// order they stand (EMIT-267); a part with no index states the variable whole, and reads as 0.
[[nodiscard]] inline cc::vector<u32> undefined_indexes_of(cc::span<u32 const> words, cc::string_view name)
{
    struct constant
    {
        u32 id;
        u32 value;
    };
    auto constants = cc::vector<constant>();
    auto undefined = cc::vector<u32>();
    for (auto at = isize(5); at < words.size();)
    {
        auto const count = isize(words[at] >> 16);
        if (count == 0)
            break;
        auto const opcode = words[at] & 0xffffu;
        if (opcode == k_op_constant && count == 4)
            constants.push_back({words[at + 2], words[at + 3]});
        if (opcode == k_op_undef)
            undefined.push_back(words[at + 2]);
        at += count;
    }
    auto const described = debug_variables_of(words);
    auto const* const v = described.named(name);
    auto result = cc::vector<u32>();
    for (auto const& s : described.statements)
    {
        auto is_undefined = false;
        for (auto const id : undefined)
            is_undefined = is_undefined || id == s.value;
        if (v == nullptr || s.variable != v->id || s.is_declare || !is_undefined)
            continue;
        auto index = u32(0);
        for (auto const& c : constants)
            if (c.id == s.first_index)
                index = c.value;
        result.push_back(index);
    }
    return result;
}
} // namespace sgl_test::native

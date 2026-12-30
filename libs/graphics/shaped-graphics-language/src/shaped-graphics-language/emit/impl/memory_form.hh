#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <shaped-graphics-language/check/checked_module.hh>
#include <shaped-graphics-language/emit/emit.hh>
#include <shaped-graphics-language/emit/impl/layout.hh>

/// How WGSL and MSL, and HLSL for a `@padding(.none)` block or a buffer of 3-vectors, are made to follow SGL's layout where their own rules would place a member elsewhere.
///
/// A memory root is a constant block or the element of a buffer.
/// Where the target's own rule lands every value of a root at SGL's offset, the root is written as the program's structs
/// are, and nothing here applies to it.
/// Otherwise the root is written as its *memory form*: one flat struct of its builtin values in memory order, each
/// declared as the target can place it at SGL's offset, with padding between them.
/// A value that fits is declared as itself; a vector that does not is split into scalars (WGSL) or packed (MSL), and a
/// matrix into its scalars.
/// A read rebuilds the value from its pieces, and a write stores each piece; nothing of it reaches the program.

namespace sgl::emit::impl
{
/// One field of a memory form's struct.
struct memory_field
{
    cc::string name;
    /// The value it holds, or is a scalar of, as the program spells it (EMIT-312); empty for padding.
    cc::string source_name;
    /// As the target spells it: `f32`, `vec2f`, `packed_float3`.
    cc::string type;
    i32 offset = 0;
    /// The field is an array of `count` values of `type`, and 0 where it is one value.
    i32 count = 0;
    /// The struct an array field holds, whose spelling the plan fills in; none for a builtin.
    check::type_id struct_type = check::type_id::none;
};

/// One builtin value of the root and the fields that hold it.
struct memory_leaf
{
    /// As `placed_leaf::path`: member positions from the root down.
    cc::vector<i32> path;
    check::type_id type = check::type_id::none;
    /// Positions in `memory_form::fields`: one where the value is a field of its own type, one per scalar where it is
    /// split.
    cc::vector<i32> fields;
    /// The fields are the value's scalars, in order, rather than the value itself.
    bool is_split = false;
    /// The field is MSL's packed spelling of the value, which a read converts back.
    bool is_packed = false;
    /// The field is HLSL's `float4x3` of a `mat3`, three whole rows, which a read narrows and a write widens (EMIT-168).
    bool is_widened = false;
    /// EMIT-178: a packed buffer element's array of `count` such values, in one field: the target's own array, its packed
    /// one (MSL), or one of every element's scalars back to back where `is_split`; 0 for any other leaf.
    i32 count = 0;
};

/// A root written as its memory form.
struct memory_form
{
    /// The struct the target declares for it, minted.
    cc::string name;
    cc::vector<memory_field> fields;
    cc::vector<memory_leaf> leaves;
};

/// The memory form of `members` placed in `space` for target `t`, or nothing where `t`'s own rule already places every
/// value there, which is also the answer for both HLSL targets.
/// A `.cpp` block (`cpp_constants`) has one on every target, HLSL included, and it splits a vector that crosses a row.
/// `stride` is the bytes one element takes where the root is a buffer's element, and 0 for a block.
[[nodiscard]] cc::optional<memory_form> memory_form_of(check::checked_module const& m,
                                                       cc::span<check::member_info const> members,
                                                       address_space space,
                                                       i32 stride,
                                                       target t);

/// The memory form of one element of a `buffer[element]` for target `t`, or nothing where `t` places it as SGL does.
[[nodiscard]] cc::optional<memory_form> element_form_of(check::checked_module const& m,
                                                        check::type_id element,
                                                        address_space space,
                                                        target t);
} // namespace sgl::emit::impl

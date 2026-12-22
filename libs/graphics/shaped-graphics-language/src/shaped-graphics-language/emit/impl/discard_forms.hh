#pragma once

#include <clean-core/container/vector.hh>
#include <shaped-graphics-language/check/checked_module.hh>

namespace sgl::emit::impl
{
/// EMIT-296: parallel to `e.stmts`, true for each `if` with no `else` whose one statement is a `discard`, where work a
/// lost pixel would spend for nothing may run after it before the entry point ends: a target that writes such an `if`
/// as one conditional discard keeps it a branch there.
///
/// That work is a texture's sample, load, gather or level-of-detail query, a read of a buffer's element or of `bytes`,
/// an atomic, a ray query, a body in the target's own text, or a loop; the `if` inside a loop meets the loop again.
/// A read of a binding's plain member, a texture's size or counts, arithmetic and the stores of the result are none of
/// it.
/// It is judged on the tree as the text writes it, each path that may follow the `if`, a `return` ending the walk
/// and a `break` going on after what it leaves.
/// A `discard` ends no path, since a lost pixel goes on as a helper.
/// A loop whose body ends in a `break` or a `return` and holds no `continue` of its own runs at most once: it is no
/// loop, as SGL's own IR keeps none of it, and its body is judged as a `once`'s.
[[nodiscard]] cc::vector<bool> discards_kept_branched(check::checked_module const& m, check::flat_entry_point const& e);
} // namespace sgl::emit::impl

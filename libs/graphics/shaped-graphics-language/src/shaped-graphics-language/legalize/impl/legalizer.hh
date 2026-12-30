#pragma once

#include <clean-core/container/vector.hh>
#include <shaped-graphics-language/check/flat_builder.hh>
#include <shaped-graphics-language/legalize/legalize.hh>

/// The passes of `legalize`, each reading the tree `out` holds and appending what it rewrites.
/// Old nodes stay where they are, so an id of the input is an id of `out`; what nothing reaches any more is dropped by `compacted`.

namespace sgl::check::impl
{
using stmt_list = cc::vector<flat_stmt_id>;

/// A mutable local of kind `temporary`: a result, a flag.
[[nodiscard]] local_id add_temporary_var(flat_builder& out, cc::string_view desired, type_id type);

/// `not x`, or `y` when `x` is `not y`.
[[nodiscard]] flat_expr_id negated(flat_builder& out, flat_expr_id x);

/// Rule C1: the body of `out.e` with every `case` written as a `switch` or as a chain of `if` over `==`.
/// It runs between two passes of the expression rules.
/// The first takes a `case` out of the block expression that held it, and leaves its patterns alone, since a pattern
/// runs only where it is reached.
/// The second lowers the conditions the chain writes, so a pattern that holds a block is lowered inside the branch
/// that reaches it.
[[nodiscard]] stmt_list lower_cases(flat_builder& out);

/// Rules E1 to E4: the body of `out.e` without a block expression, with `and` / `or` only over operands without effects.
/// Also reads a `once` as a block and a `break` as a leave, so the exit pass meets one kind of exit.
[[nodiscard]] stmt_list lower_expressions(flat_builder& out, legalize_options const& options);

/// Rules X1 to X5 over what `lower_expressions` returned: no block and no leave is left.
[[nodiscard]] stmt_list lower_exits(flat_builder& out, stmt_list const& body, legalize_options const& options);

/// Rule V0, first: no check and no `assert` is left, since no target writes one, and neither is what computed its condition.
/// LEGAL-73: a guard of what has no value (CHK-550) is lowered as an assert under `report` and `abort`, and dropped else.
[[nodiscard]] stmt_list erase_checks(flat_builder& out,
                                     stmt_list const& body,
                                     bool erases_prints,
                                     bool lowers_asserts,
                                     undefined_guard guards = undefined_guard::none);

/// LEGAL-70: every print of a finished core tree as statements, so what folding removed gets no site.
[[nodiscard]] stmt_list expand_prints(flat_builder& out, stmt_list const& body, legalize_options const& options);

/// LEGAL-71: whether `e` holds a shadow of workgroup memory, or zeroes that memory, which `expand_workgroup` writes.
[[nodiscard]] bool has_workgroup_shadow(flat_entry_point const& e);

/// LEGAL-71: the shadow's reads and marks as atomics, and the prologue ahead of `body`, of a finished core tree.
[[nodiscard]] stmt_list expand_workgroup(flat_builder& out, stmt_list const& body, legalize_options const& options);

/// The prelude's declaration of reserved binding `name`, or none where this prelude holds no such thing.
[[nodiscard]] symbol_id reserved_symbol_of(checked_module const& m, cc::string_view name);

/// LEGAL-70: `n` as statements into `into`, and its site in the entry point's table.
void expand_print(flat_builder& out,
                  flat_stmt const& s,
                  flat_print const& n,
                  legalize_options const& options,
                  stmt_list& into);

/// Rule G1, before every other: each operation that may have no value is a block that tests its operands first (LEGAL-65).
/// With `undefined_guard::none` it is `body` as it is.
[[nodiscard]] stmt_list guard_undefined(flat_builder& out, stmt_list const& body, legalize_options const& options);

/// LEGAL-72, right after G1: whether `e` holds a local array its let states `@indexed(.select)` (CHK-538).
[[nodiscard]] bool has_selected_arrays(checked_module const& m, flat_entry_point const& e);

/// LEGAL-72: each such array of `out.e` as one local per element, a read at a run-time index a choice among them and a
/// store one assignment per element under its test; `body` as it is where there is none.
[[nodiscard]] stmt_list lower_selected_arrays(flat_builder& out, stmt_list const& body);

/// Whether `s` is a float, a half or a double that is a NaN or an infinity, which no fold makes or reads.
[[nodiscard]] bool is_non_finite(scalar const& s);

/// Whether F1 (LEGAL-58) folds the float call `name` of these constant arguments: none is a NaN or an infinity, and the
/// sign of a zero it gives is not the target's to decide; LEGAL-74 reads an exponent as constant by the same rule.
[[nodiscard]] bool folds_float_call_of(cc::string_view name, bool is_stated_precision, cc::span<scalar const> arguments);

/// LEGAL-74, right after G1: whether `e` holds a `pow` whose exponent is a constant integer 0 to 256 (EMIT-294).
[[nodiscard]] bool has_constant_powers(checked_module const& m, flat_entry_point const& e);

/// LEGAL-74: each such `pow` of `out.e` as a block that binds its base and leaves with a chain of multiplications,
/// rewritten in place; `body` as it is.
[[nodiscard]] stmt_list lower_constant_powers(flat_builder& out, stmt_list const& body);

/// LEGAL-75, right after LEGAL-74: whether `e` holds a `%` of floats or halves.
[[nodiscard]] bool has_float_remainders(checked_module const& m, flat_entry_point const& e);

/// LEGAL-75: each such `%` of `out.e` as a block that binds its operands and leaves with EMIT-309's form.
/// The form is its float guarantee's, written lane by lane, a half computed as a float.
[[nodiscard]] stmt_list lower_float_remainders(flat_builder& out, stmt_list const& body);

/// What ends the invocation of the entry point's stage where an `assert` failed or a guard tripped, appended to `into`.
/// A stage that returns nothing returns, a pixel stage discards, and a stage with a result returns one that culls what
/// it is part of; nothing for a stage it does not know how to end.
void end_invocation(flat_builder& out, stmt_list& into);

/// Rule V1: no local, assignment or result of type void is left, and what evaluating one did stays as an `eval`.
[[nodiscard]] stmt_list erase_void(flat_builder& out, stmt_list const& body);

/// Rule X7, over a core body: a `once` whose every `break` can become a branch is its body, in place, and what follows
/// each `break` is written into the side of its `if` that runs on; never into both, so nothing is written twice.
[[nodiscard]] stmt_list dissolve_onces(flat_builder& out, stmt_list const& body);

/// Rules F1, F2, L1 and L2, last, over a core body: what is constant is its literal, written in place, a branch on
/// one is the side it takes, a let whose value repeats a let in scope reads that one instead, and a let nothing reads
/// is gone where its value has no effect and always has a value.
[[nodiscard]] stmt_list simplify_lets(flat_builder& out, stmt_list const& unfolded);

/// `e` with `body` as its body and only the nodes `body` reaches, numbered in the order a walk meets them.
[[nodiscard]] flat_entry_point compacted(checked_module const& m, flat_entry_point const& e, stmt_list const& body);
} // namespace sgl::check::impl

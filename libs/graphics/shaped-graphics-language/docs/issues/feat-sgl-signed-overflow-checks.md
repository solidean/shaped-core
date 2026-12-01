---
created: 2026-12-01
refs:
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/evaluation.md
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/builtins/register_scalar_math.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/builtins/register_64_bit_math.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/check/check_constants.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/legalize/legalize_guards.cc
---

# Finding signed integer overflow: the interpreter, constant folding and a checked build

Since 2026-12-01 a signed integer sum, difference, product, negation, `abs` or left shift its type does not hold has no value (EVAL-150), Julius' decisions, for `int`, `short` and `long` alike.
It was wrapping before, but HLSL compiled through DXC never kept that promise: DXC marks a signed add `nsw` and folds on it.
With `x` the largest int, `for k in x ..= x + 18` ran 19 values on dx12 through DXC and none on every other route.

Nothing finds such an overflow yet, and that hole is accepted for now: the checks may be expensive and need design, so they were deferred, not forgotten.
A test that overflows passes or fails on the wrapped value, and a shader that overflows does whatever its target's compiler made of it.

## What happens today

- The interpreter wraps, two's complement, at 16, 32 and 64 bits alike, which is one of the behaviours an undefined result allows, never a check.
- A constant `int`, `short` or `long` sum, difference, product, negation, `abs` or left shift outside its type is `constant-not-representable` (CHK-312).
  WGSL refuses an `int`'s, and a `short`'s and a `long`'s are judged alike.
- Legalization's folding (LEGAL-58) folds an `int` to the interpreter's wrapped value, where it leaves EVAL-84's operations with no value to the target.
- No robustness profile guards it: `report`, `abort` and `define` guard division, indices and the maths builtins (LEGAL-65), not `+`, `-`, `*`, a negation, `abs` or `<<`.
- The native DXIL and SPIR-V writers mark a signed `+`, `-`, `*` and negation a program wrote `nsw` and `NoSignedWrap` (EMIT-299), so a driver folds on them as DXC's LLVM does.
  A signed `<<` is left unmarked, as DXC leaves it: mark `shl` once the checks exist, which find a shift into the sign bit that worked before.
  A guard would have to drop the mark of what it guards, since an overflow under `define` gives the wrapped value.

## The checks that could find it

The natural home is a robustness-profile guard (LEGAL-65), beside the guards of a division, an index and the maths builtins: an overflow is one more operation with no value.
The rest are the interpreter's side of the same rule and the constant side of it.

- **The interpreter**, reporting EVAL-85's `program-error` at a signed `+`, `-`, `*`, negation, `abs` or `<<` that overflows, as it reports a division by zero.
  The evaluators are per operation already, so the cost is a branch each.
  But every test that leans on wrapping today then fails, a hash written in `int` among them, and some generated or prelude code may.
  It may want to be a checking profile of the interpreter rather than its default, and which one a test runs is part of the design.
- **Constant folding**, LEGAL-58 leaving an overflowing fold to the target as it leaves a division by zero; CHK-312 refuses a constant `short` and `long` already.
- **A robustness-profile guard**, guarding signed arithmetic as LEGAL-65 guards a division, under the profiles that exist (LEGAL-68's `define` included).
  `report` would name the operation and its operands at its `.sgl` line, `abort` end the invocation, and `define` give the wrapped value.
  Arithmetic is far more frequent than division, so a guard on each is a real cost even in a development build, and range facts would have to drop most of them first.
  The direction below replaces the guard on each by one flag.
- **A sanitizer-style checked build**, the same guards as a debug option of its own, separate from the profiles a release keeps.

## The direction for the guards (Julius, 2026-12-01)

- **`define` gives the wrapped value.**
  *Provisional: revisit when the checks are designed.*
  It is no spec rule, since no guard exists yet: until one does, nothing defines an overflow under any profile.
- **`abort` and `report` track a bool, not a branch per operation.**
  Each signed operation sets an overflow flag from its own arithmetic (an or of the overflow bits, with no branch).
  The flag is tested once, ahead of the first side effect: before a write, and maybe before a read.
  Where it is set, `abort` ends the invocation and `report` reports, at that point rather than at the operation that overflowed.
  So the cost is the flag's arithmetic per operation and one test per side effect, which range facts can drop further.
  What `report` can name then is the side effect it stopped and the flag, not each operand; whether it keeps the first overflowing operation's site is part of the design.

## Decided with it

What else is undefined was decided beside this issue (Julius, 2026-12-01): `-x` and `abs(x)` of the most negative value have no value.
Neither has a left shift of a signed value whose exact value, `x` times 2 to the count, its type does not hold (EVAL-150, EVAL-86).
The most negative value divided by -1 has no value already (EVAL-84).

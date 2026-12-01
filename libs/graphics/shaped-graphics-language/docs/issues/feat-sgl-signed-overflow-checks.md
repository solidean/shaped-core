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

Since 2026-12-01 a signed integer sum, difference or product its type does not hold has no value (EVAL-150), Julius' decision.
It was wrapping before, but HLSL compiled through DXC never kept that promise: DXC marks a signed add `nsw` and folds on it.
With `x` the largest int, `for k in x ..= x + 18` ran 19 values on dx12 through DXC and none on every other route.

Nothing finds such an overflow yet, and that hole is accepted for now: the checks may be expensive and need design, so they were deferred, not forgotten.
A test that overflows passes or fails on the wrapped value, and a shader that overflows does whatever its target's compiler made of it.

## What happens today

- The interpreter wraps, two's complement, at 16, 32 and 64 bits alike, which is one of the behaviours an undefined result allows, never a check.
- A constant `int` sum, difference, product, negation, `abs` or left shift outside the ints is already `constant-not-representable` (CHK-312), since WGSL refuses it.
- A constant `short` or `long` that overflows folds to its wrapped value with no diagnostic: WGSL has neither type, so CHK-312 holds no rule of them.
- Legalization's folding (LEGAL-58) folds an `int` to the interpreter's wrapped value, where it leaves EVAL-84's operations with no value to the target.
- No robustness profile guards it: `report`, `abort` and `define` guard division, indices and the maths builtins (LEGAL-65), not `+`, `-` and `*`.
- The native DXIL and SPIR-V writers mark no `nsw` or `NoSignedWrap`, which is correct either way; they may now, and gain what DXC gains.

## The checks that could find it

The natural home is a robustness-profile guard (LEGAL-65), beside the guards of a division, an index and the maths builtins: an overflow is one more operation with no value.
The rest are the interpreter's side of the same rule and the constant side of it.

- **The interpreter**, reporting EVAL-85's `program-error` at a signed `+`, `-` or `*` that overflows, as it reports a division by zero.
  The evaluators are per operation already, so the cost is a branch each.
  But every test that leans on wrapping today then fails, a hash written in `int` among them, and some generated or prelude code may.
  It may want to be a checking profile of the interpreter rather than its default, and which one a test runs is part of the design.
- **Constant folding**, refusing a constant `short` or `long` that overflows as CHK-312 refuses an `int`, and LEGAL-58 leaving an overflowing fold to the target as it leaves a division by zero.
- **A robustness-profile guard**, guarding signed arithmetic as LEGAL-65 guards a division, under the profiles that exist (LEGAL-68's `define` included).
  `report` would name the operation and its operands at its `.sgl` line, `abort` end the invocation, and `define` give the wrapped value.
  Arithmetic is far more frequent than division, so a guard on each is a real cost even in a development build, and range facts would have to drop most of them first.
- **A sanitizer-style checked build**, the same guards as a debug option of its own, separate from the profiles a release keeps.

## Open with it

What else becomes undefined is a separate decision, not this issue's.
That is `-x` and `abs(x)` of the most negative value, and whether a left shift into or past the sign bit stays defined; the most negative value divided by -1 has no value already (EVAL-84).

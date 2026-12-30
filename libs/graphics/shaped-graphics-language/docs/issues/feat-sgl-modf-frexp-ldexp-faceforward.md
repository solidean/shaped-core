---
created: 2026-12-05
tags: [builtins]
---

# SGL has no modf, frexp, ldexp or faceforward

HLSL and GLSL both have the four; the HLSL migration guide (docs/migrate-from-hlsl.md) gives a workaround for each.

- **`modf` is not `mod` or `%`**: it splits `x` into a whole part toward zero and the rest, `x - trunc(x)`.
  SGL's `mod` floors and its float `%` truncates (checking.md, CHK-313), so the fraction is `x % 1.0` and the whole part `trunc(x)`; a builtin would only save the pair.
  It may not be worth one; decide before building.
- **`frexp` / `ldexp`**: a mantissa and exponent, and back; no exact workaround through `log2` and `exp2`.
- **`faceforward(n, i, nref)`**: `n` if `dot(nref, i) < 0`, else `-n`; a one-liner in SGL today.

A builtin touches the C++ registry, the four emitters and the generated `prelude/builtins.sgl`.

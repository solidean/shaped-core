---
created: 2026-11-30
parent: epic-sgl-native-ir-targets
refs:
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md
  - file: libs/graphics/shaped-graphics-language/tests/emit/native-debug-variables-test.cc
  - file: docs/plans/sgl-native-debug-info-gaps.plan.md
---

# Locals `full` debug info does not yet describe as EMIT-267 asks

EMIT-267 has a native route at `native_debug_info = full` describe each local the source wrote, a parameter included, in the scope of its function, with its value followed.
After 6fb073925 (the full debug-info fix of Quest3D's bug B26-H2H54) these still miss it; 4b2eb4e8c names them as known gaps.
None changes an instruction: each is a variable missing, scoped to the wrong function, or stated in fewer places than its value lives.

Each example is checked with `sgl emit --entry cs --target spirv --debug-info full` and `spirv-dis`, counting each `DebugLocalVariable`'s `DebugValue` and `DebugDeclare`.

## A struct split into fields that reuse existing locals

The split records no pieces, so neither the struct nor a parameter bound to it is described.
This predates 6fb073925.

```sgl
struct Pair:
    a: float
    b: float

binding work:
    values: mut buffer[float]

fun sum(p: Pair) -> float:
    let t = p.a + p.b
    return t

@compute(1) fun cs(@thread_id id: int3){work}:
    let x = work.values[0]
    let y = work.values[1]
    let s = Pair(a = x, b = y)
    work.values[2] = sum(s)
```

Described: `x`, `y` in `cs`, `t` in `sum`.
Neither `s` nor `p` is.

## A literal parameter whose every read a fold removed

```sgl
binding work:
    values: mut buffer[float]

fun pick(v: float, n: int) -> float:
    let r = if n > 0 => v else -v
    return r

@compute(1) fun cs(@thread_id id: int3){work}:
    work.values[1] = pick(work.values[0], 2)
```

Described: `v` and `r` in `pick`; `n`, bound to `2`, is not: its one read folded away with the comparison.

## A callee with no statement of its own

An arrow body has no statement to open its function's scope, so its parameter is scoped to the caller.

```sgl
binding work:
    values: mut buffer[float]

fun twice(v: float) -> float => v * 2.0

@compute(1) fun cs(@thread_id id: int3){work}:
    let a = work.values[0]
    work.values[1] = twice(a)
```

Described: `a` and `v`, both in `cs`; no `DebugFunction` names `twice`.

## `mut` and lambda parameters

```sgl
binding work:
    values: mut buffer[float]

fun bump(c: mut float, by: float):
    c = c + by

@compute(1) fun cs(@thread_id id: int3){work}:
    let mut total = work.values[0]
    bump(mut total, work.values[1])
    work.values[2] = total
```

Described: `total` in `cs`, `by` in `bump`; `c` is not.

```sgl
binding work:
    values: mut buffer[float]

fun apply(f: (float) -> float, x: float) -> float => f(x)

@compute(1) fun cs(@thread_id id: int3){work}:
    let k = work.values[1]
    work.values[2] = apply(w => w * k, work.values[0])
```

Described: `k` and `x`, both in `cs` (`apply` is an arrow body, as above); the lambda's `w` is not.

## A parameter bound to a mutable local

One bound to a caller's `let mut` is stated only at its reads (4b2eb4e8c: the caller's stores stand before the call, outside the callee).
Between them a debugger shows it optimized out, though its value lives.
No small example shows it yet: in a probe whose callee reads the parameter once, after another statement, it was stated where the body starts, as one bound to an immutable local is.

---
created: 2026-12-01
parent: epic-sgl-native-ir-targets
tags: [sgl]
refs:
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/legalize/legalize_lets.cc
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/legalization.md
---

# An unread `let` naming one part of a value is not described at `full`

EMIT-267 has a native route at `native_debug_info = full` describe each local the source wrote.
A `let` that nothing reads, naming a single part of another value, is not described: no `debug_value` of it reaches `ir::load_used_parts` (EMIT-298), nor any pass after it.
Examples are `let x = o.m.x` where the program reads only `o.m.x + o.m.y`, and `let s = v.wy` that nothing reads.

It predates the load narrowing of b85d79728, 4566221f8 and 509312676.
The value need not come from a buffer: a struct a function returns loses it the same way.
None of this changes an instruction: the variable is only missing from the debug info.

## Where it goes

The `let` is gone before lowering.
L2 (LEGAL-57, `let_simplifier::drop_unread` in `legalize/legalize_lets.cc`) drops a let nothing reads whose value has no effect and always has one, and it does so at `full` as at `none`.
So lowering never sees the local, and no `debug_variable` names it.
The text targets lose the same `let`: `--target hlsl-dx12` writes neither `x` nor `s`.

A fix cannot keep the `let` alive at `full` for the code's sake: EMIT-267 has `full` change no instruction but the debug ones, and keep alive no value the program does not read.
It may describe the variable by a value the program computes anyway, `o.m.x` here, and leave the rest optimized out.

## Probe

`ir::dump` of the program after lowering, after `construct_ssa` and before `load_used_parts`, printed from a temporary hook in `ir/pipeline.cc`.
The compile is `sgl emit --entry cs --target spirv --debug-info full`; `--target dxil` lowers the same.

```sgl
struct Inner:
    x: float
    y: float
    z: float

struct Outer:
    m: Inner
    w: float

binding work:
    items: buffer[Outer]
    vectors: buffer[float4]
    values: mut buffer[float]

@compute(1) fun cs(@thread_id id: int3){work}:
    let o = work.items[id.x]
    let x = o.m.x
    work.values[0] = o.m.x + o.m.y
    let v = work.vectors[id.x]
    let s = v.wy
    work.values[1] = v.x
```

All three dumps hold the same three `debug_value`s, the first right after lowering:

```text
    debug_value v0:id %1 0
    debug_value v1:o %6 0
    debug_value v2:v %17 0
```

No variable is made for `x` or `s`.

The same with values built by a function:

```sgl
struct Inner:
    x: float
    y: float
    z: float

binding work:
    values: mut buffer[float]

fun made(a: float) -> Inner:
    return Inner(x = a, y = a * 2.0, z = a * 3.0)

fun spread(a: float) -> float4:
    return float4(a, a + 1.0, a + 2.0, a + 3.0)

@compute(1) fun cs(@thread_id id: int3){work}:
    let a = work.values[id.x]
    let m = made(a)
    let x = m.x
    work.values[0] = m.x + m.y
    let v = spread(a)
    let s = v.wy
    work.values[1] = v.x
```

```text
    debug_value v0:id %1 0
    debug_value v1:a %5 0
    debug_value v2:a %5 0
    %8: f32 = fmul %5 0x40000000
    debug_value v3:m %8 1
```

Again neither `x` nor `s` is described.
Two more gaps show here, which may share the cause: `m` is described only at leaf 1, its `y`, and not at its `x`, which is `a`, and `v` is not described at all.
The first fits L4 (LEGAL-61), whose field built from a local nothing writes is that local with no `let` of its own.

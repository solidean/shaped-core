---
created: 2026-11-30
parent: epic-sgl-native-ir-targets
tags: [sgl]
refs:
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/dxil/impl/writer_lines.cc
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md
closed: 2026-12-04
resolution: fixed
---

# DXIL at `full` states a caller's variable at a line of a callee inlined into it

D3D12's debug layer runs LLVM's verifier on the `ILDB` part.
For SGL's DXIL at `native_debug_info = full` (EMIT-267) it prints "mismatched subprogram between llvm.dbg.value variable and !dbg attachment".
It is printed only: the pipelines are still created, and the variables still read in a debugger.

## Measured

Over every SGL compile of shaped-graphics' tests at `full` on the RTX 5080, debug layer on: 312 reports before 6fb073925 (the full debug-info fix of Quest3D's bug B26-H2H54), 301 after.
That merge's 47e294f06 and 4b2eb4e8c took the debug layer's other two reports to none: "class/union requires a filename" and "llvm.dbg.value intrinsic requires a !dbg attachment".
This one is older and stays.

## Example

A store through a `mut` parameter:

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

`sgl emit --entry cs --target dxil --debug-info full`, read with `dxc -dumpbin`:

```llvm
call void @llvm.dbg.value(metadata float %7, i64 0, metadata !24, metadata !26), !dbg !29 ; var:"total" func:"cs"
!24 = !DILocalVariable(tag: DW_TAG_auto_variable, name: "total", scope: !15, ...)   ; !15 = cs
!29 = !DILocation(line: 5, scope: !18, inlinedAt: !30)                              ; !18 = bump
```

`total`, a variable of `cs`, is stated at `bump`'s line 5, whose scope is `bump`'s subprogram.

## Cause

The statement takes the location of the instruction it follows, here the store inside the inlined `bump`, while its variable belongs to the caller.
LLVM requires a `llvm.dbg.value`'s `!dbg` to share its variable's subprogram (through `inlinedAt`).

## How to fix it

The DXIL writer has to know each debug statement's subprogram when it sets its location.
A caller's variable then takes a location in the caller: the call site's, as the `inlinedAt` of the callee's line names it.
An attempt on the B26-H2H54 branch predicted the subprogram from the instructions around the statement instead; it misfired and was backed out.
A test can check, over slib's every-entry-point compile, that each `llvm.dbg.*` call's location and variable share a subprogram, as it already checks each carries a location.

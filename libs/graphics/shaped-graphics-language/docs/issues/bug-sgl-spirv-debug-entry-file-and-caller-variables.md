---
created: 2026-12-03
parent: epic-sgl-native-ir-targets
tags: [sgl]
refs:
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/spirv/impl/writer_variables.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/dxil/impl/writer_lines.cc
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md
---

# SPIR-V's debug info names a pipeline stage's file wrong, and states a caller's variable in its callee's scope

DXIL's debug info had both faults and has them fixed (EMIT-257, EMIT-267); SPIR-V's `NonSemantic.Shader.DebugInfo.100` still has them.
No validator and no driver refuses either: a Vulkan debugger shows the wrong thing, nothing fails.

## The entry point's file

`declare_debug_info` in `ir/spirv/impl/writer_variables.cc` takes the entry point's file from the first place inlined through no call.
A pipeline stage's body may start with the prelude's statements that make its parameter: an `@intersection` stage's `procedural_box`, from `raytracing.sgl`.
Its `DebugFunction` and the compilation unit then name `raytracing.sgl`, though each `DebugLine` still names its own file, so stepping shows the right lines.
DXIL's writer had the same rule and took the prelude's file; it now reads `line_table::entry_file`, the file declaring the entry point, which `emit.cc` sets.
The fix here is the same: read `line_table::entry_file`, and keep the current rule where it is -1.

## A caller's variable written in its callee

A store through a `mut` parameter computes the caller's variable's new value in the inlined callee:

```sgl
fun bump(c: mut float, by: float):
    c = c + by                       # line 5

@compute(1) fun cs(@thread_id id: int3){work}:
    let mut total = work.values[0]
    bump(mut total, work.values[1])  # line 9
```

`describe` states `total`'s `DebugValue` under the scope `debug_line_before` stated for the instruction: bump's, inlined at line 9.
`total` is a `DebugLocalVariable` of `cs`'s `DebugFunction`, so a debugger may not show its new value until the code is back in `cs`.
DXIL's `writer::locate_debug` states such a value at the call the variable's function makes (line 9, in `cs`'s scope, with the variable's own `inlinedAt` chain).
The fix here: state a `DebugScope` of that call site, with its `DebugInlinedAt`, before such a `DebugValue`, and the instruction's scope again after it.

## Test

The shaped-shader-library's `sgl-native-line-table-test.cc` checks DXIL's `ILDB` part for both, through DXC's disassembly (`scope_problems`, `lines_stating`).
A SPIR-V twin would read the module's `DebugFunction`, `DebugScope` and `DebugValue` instructions the same way, for the sphere stage and the `bump` example.

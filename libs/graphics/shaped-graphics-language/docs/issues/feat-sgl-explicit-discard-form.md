---
created: 2026-12-02
priority: normal
tags: [performance, emit]
refs:
  - file: libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md
  - symbol: EMIT-296
  - symbol: EMIT-238
  - symbol: EMIT-117
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/flatten.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/emit/impl/discard_forms.cc
---

# An author's own choice of how a discard is written, over EMIT-296's rule

EMIT-296 writes a dx12 discard flat where nothing costly may follow it, and keeps its branch where something may.
That is a heuristic over an operation's kind, and an author who measured a shader knows better than it.
This asks for a way to say so at the discard, as `@unroll(n)` (CHK-578) says how a loop is unrolled.
It also asks the second question a discard has, whether it ends the invocation or demotes it to a helper, which only SPIR-V can tell apart.

## Two levers

- **Flat or branched**, on DXIL and HLSL for dx12.
  Flat is `dx.op.discard(i32 82, i1 %c)` with no branch, `clip(c ? -1.0 : 1.0)` in the text; branched is a branch around `dx.op.discard(i32 82, i1 true)`.
  SPIR-V has no flat form: its demote takes no condition, so it is always branched.
- **Demote or terminate**, on SPIR-V alone.
  SGL writes `OpDemoteToHelperInvocation` (EMIT-238): the invocation goes on as a helper, and a neighbour's derivatives stay defined.
  `OpTerminateInvocation`, core in the SPIR-V 1.6 SGL writes, ends it, so a quad neighbour's derivative after it is undefined.
  So terminate is correct only where no derivative, implicit-level sample, level query, quad operation or subgroup operation may follow the discard.
  It is also an EMIT-238 change, which today says a discard terminates on no native route.

DXIL has one discard, op 82, whose meaning is D3D's demote; no op or attribute says terminate, and DXC writes HLSL's `discard` and `clip` both as op 82.
DXC's SPIR-V for vulkan1.3 writes both as a branch around `OpDemoteToHelperInvocation`, and before 1.3 around `OpKill`.
So on D3D12 whether a lost pixel stops is the driver's choice, and flat or branched is the only lever SGL holds there.

## What was measured

On Quest3D, an RTX 5080 under D3D12; Vulkan was not measured.

- **The nature shadow pass**, an alpha cut and almost nothing after it: flat 10 to 15% faster than branched (1.578 ms branched, 1.418 ms DXC's flat `clip`, 1.419 ms SGL's flat DXIL).
- **The nature gbuffer pixel stage**, three discards: five material taps before them, two screendoor dither taps after the first.
  Branched 4.47 ms, flat 5.26 ms: flat 18% slower.

The likely mechanism is that a branch around `discard(true)` lets the driver stop a lost pixel, where a flat discard keeps it running through what follows.
That is unconfirmed: nobody read NVIDIA's compiled code of the two forms, which Nsight Graphics' shader profiler shows.
Terminate on Vulkan has no measurement at all.

## The rule an explicit form overrides

EMIT-296: a discard an `if` alone guards is flat on dx12 where nothing costly may follow it before the entry point ends.
Costly is a texture's sample, load, gather or level-of-detail query, a read of a buffer's element or of `bytes`.
So are an atomic, a ray query, a target's own text, and a loop, the one around the discard included.
A read of a binding's plain member, arithmetic and the stores of the result are not.

## Open questions

- **Syntax**: an attribute on the `discard`, such as `@discard(.flat)` or `@flat discard`, or a builtin, `discard_if(c)`, or one attribute on the `if` that guards it.
  A flat discard needs a condition, so an attribute on a bare `discard` must name the `if` around it.
- **Names**: one set for both levers (`.flat`, `.branched`, `.terminate`), or two attributes, as the levers are independent.
- **The default**: EMIT-296's rule as now, or a fixed form, with the rule an option.
- **A route with one form**: whether `.flat` on SPIR-V, WGSL or MSL is ignored, a warning, or refused.
  `@unroll(false)` is a hint every target may ignore (CHK-414); `.terminate` is not, since it changes what a neighbour's derivative gives.
- **Terminate's check**: whether the checker refuses `.terminate` where a derivative, an implicit-level sample, a level query or a quad or subgroup operation may follow, or the author's word is taken.
- **Whether terminate is worth having**: it needs a Vulkan measurement first, and a driver may already stop a demoted quad that no derivative needs.

## Open questions about the rule itself

Each is to be settled with a measurement of the two forms, not by argument.

- **Quad and subgroup operations**: neither route counts one as costly.
  A subgroup operation leaves helpers out, but a quad operation and a derivative use them, so a lost pixel may still work for its neighbours.
- **Constant data read at a dynamic index**: neither route counts it as costly, a constant array's element `planes[i]` nor the IR's constant tables.
  A GPU may read an indexed constant on a slower path than a fixed one.
- **A `for` whose count is a constant one**: both routes keep a discard before it branched, since SGL's IR keeps that loop.
  A loop whose body ends in a `break` is no loop to either; whether a known count of one should be none too is open.
- **Nested ifs**: SGL's DXIL writes `if a: if b => discard` as one discard of `a and b` with no branch.
  The text writes `if (a) { clip(...); }`, which keeps the outer branch; both decide the discard alike, but the text's form has a branch more.

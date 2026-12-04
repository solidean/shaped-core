# AMD D3D12: a raygen reads `not` of a bool its loop carries as true, once the closest hit traces

**Status:** reproduced standalone, reported to AMD; worked around in SGL's DXIL writer (EMIT-303).
**Filed:** with AMD on 2026-12-03 through the AMD Bug Report Tool 1.7 (Adrenalin 26.11.2), which returns no ticket number or link.
It was sent from the machine with the RDNA 2 iGPU, so its collected system data is that machine's; the report says the RX 9070 XT is in another machine.
The report carries a standalone package: `repro.cc`, the containers with their disassembly, `shader.hlsl` and a `cl` build script, with no Python.
A reply comes by email, if any.
**Affects:** AMD Radeon RX 9070 XT (RDNA 4), D3D12 driver 26.11.2 (32.0.32029.2010), Windows 11 Pro 10.0.26300, on the system D3D12 runtime.
The RDNA 2 iGPU beside it (32.0.21042.62), the Arc B580 (32.0.101.9150) and WARP (10.0.26100.9818) run the same containers right.
**Found by:** shaped-viewer's path tracer, whose escaped rays took the environment at full weight on native DXIL.
Four checks of `shaped-viewer-test` failed there, `sv - a surface's emission and an area light's nits are the same radiance` among them.

## What happens

A raygen traces in a loop and carries a bool, `reachable`, from one iteration's hit to the next.
Each of four rays hits the one triangle, whose closest hit says the segment after it is reachable, and the ray back escapes.
The escape stores 50 where it reads `not reachable` as false, and 100 where it reads it as true.
`reachable` is true, so every lane must store 50.

```
pipeline                                 raygen's `not reachable`   closest hit     RX 9070 XT                   RDNA 2 iGPU, Arc B580, WARP
---------------------------------------  -------------------------  --------------  ---------------------------  ---------------------------
rg-xor.dxil, ms.dxil, ch.dxil            xor reachable, true        traces a ray    wrong: {100, 100, 100, 100}  {50, 50, 50, 50}
rg-icmp.dxil, ms.dxil, ch.dxil           icmp eq reachable, false   traces a ray    {50, 50, 50, 50}             {50, 50, 50, 50}
rg-xor.dxil, ms.dxil, ch-without-trace   xor reachable, true        traces nothing  {50, 50, 50, 50}             {50, 50, 50, 50}
dxc.dxil                                 folded into the select     traces a ray    {50, 50, 50, 50}             {50, 50, 50, 50}
```

`rg-xor.dxil` and `rg-icmp.dxil` differ in that one instruction, `%27` in their disassembly.
Each part of the trigger was cut on its own while reducing, and the bug went away without it:
- **the `xor`**: a select on `reachable` itself, its two values swapped, runs right, and so does `icmp eq`;
- **the loop**: the same two traces written straight, with no `phi` for `reachable`, run right;
- **the closest hit's own trace**: without it the raygen runs right, while with it the miss of its ray type and its result do not matter.

What reads the `xor` does not matter: a `select` on it, a branch on `or (icmp eq b, 0), (xor reachable, true)`, and its value converted to an int all read true.
Compute shaders that negate a loop-carried bool, with no trace, ran right in every shape tried.
Hypothesis: the defect sits where the driver splits a raygen at its traces for a pipeline that recurses, and carries an `xor` of a loop-carried `i1` across the split.

## Why it is not our bug

`repro.cc` is D3D12 and the C++ standard library, and the containers are validated and signed.
`xor i1 b, true` is the form LLVM itself writes for a `not` of an `i1`, and `icmp eq i1 b, false` computes the same value.
DXC folds a `not` into what consumes it, which is why DXC's `dxc.dxil` of the same program holds no `xor` and runs right.
So HLSL through DXC cannot reach the defect, and a DXIL producer that keeps a `not` does.

## The files

| file | what it is |
|---|---|
| `repro.cc` | the harness: one triangle, the libraries given as one ray-tracing pipeline, a 4 x 1 launch, the four words read back |
| `run.py` | builds the harness, runs the four pipelines on every adapter and on WARP, prints a verdict |
| `shader.sgl` | what `rg-*.dxil`, `ms.dxil`, `ch.dxil` and `ch-without-trace.dxil` were written from, by SGL's `sgl emit --target dxil` |
| `shader.hlsl` | the same program as HLSL, for reading, and the source of `dxc.dxil` (DXC 1.9.2609.5, `-T lib_6_6 -O3`) |
| `*.dxil` | the containers, one entry point each but `dxc.dxil`, which holds all three |
| `*.ll` | their disassembly, from `dxc -dumpbin` |

The pipeline's layout, which `repro.cc` builds:
- a global root signature of two root descriptors, the UAV at `u1` (four ints, the result) and the top level at `t0`;
- two ray types: 0 has the miss `ms` and the hit group `hits` over the closest hit `ch`, and 1 has null records;
- a payload of 8 bytes, attributes of 8, and a recursion depth of 2.

## Reproducing it

    uv run run.py

It runs the four pipelines on every hardware adapter DXGI lists, and on WARP, and prints each one's driver version.
It exits 1 when an AMD adapter runs the `xor` raygen wrong and every control right, 0 when every AMD adapter runs all four right, and 2 when the run is inconclusive.

Without uv, build the harness from a Visual Studio developer prompt and run one pipeline at a time:

    cl /O2 /std:c++20 /EHsc /MD repro.cc /Fe:repro.exe
    repro.exe rg-xor.dxil ms.dxil ch.dxil --adapter "RX 9070"

`--adapter` takes a substring of the adapter's name, `--adapter-index` DXGI's index of it, and `--warp` WARP.
`clang-cl` builds it with the same flags.

## What we do about it in the tree

EMIT-303: SGL's DXIL writes every `not` of a bool as `icmp eq b, false`, never as `xor b, true`, on every vendor.
`writer::negated_bool` in shaped-graphics-language's DXIL writer is the one place, and it names this directory.

## What to re-check after a driver update

Run `uv run run.py`.
Once it exits 0 on every AMD driver we care about, EMIT-303 may go, and `branch-ir-test.cc`'s test of it with it.

## Draft upstream report

The report filed with AMD on 2026-12-03 grew from this draft, with the controls' results inline.

**Title:** D3D12 raygen reads `xor i1 %phi, true` as true when the pipeline's closest hit calls TraceRay (RX 9070 XT, 26.11.2)

**Environment:** Radeon RX 9070 XT, Adrenalin 26.11.2 (32.0.32029.2010), Windows 11 Pro 10.0.26300, system D3D12 runtime.

**Summary:**
In a ray-tracing pipeline whose closest hit traces a ray of its own, a raygen loop carries an `i1` across its TraceRay calls.
At the loop's exit, `xor i1 %reachable, true` evaluates to true although `%reachable` is true.
Replacing that one instruction with `icmp eq i1 %reachable, false` gives the right result, as do WARP, an RDNA 2 iGPU (32.0.21042.62) and an Arc B580.
The defect also disappears when the closest hit does not trace, or when the loop is written straight so that no `phi` carries the bool.

**Steps:** build `repro.cc` and run `repro.exe rg-xor.dxil ms.dxil ch.dxil --adapter "RX 9070"` (or `uv run run.py` for every adapter and control).

**Expected:** `values {50, 50, 50, 50}`.

**Actual:** `values {100, 100, 100, 100}`.

**Attachments:** this directory; `rg-xor.ll` and `rg-icmp.ll` show the one-instruction difference.

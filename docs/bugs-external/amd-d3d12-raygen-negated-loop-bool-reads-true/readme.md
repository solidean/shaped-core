# AMD D3D12: a raygen reads `not` of a bool its loop carries as true, once the closest hit traces

**Status:** reproduced standalone, not yet filed upstream; worked around in SGL's DXIL writer (EMIT-303).
**Affects:** AMD Radeon RX 9070 XT (RDNA 4), D3D12 driver 26.11.2 (32.0.32029.2010), Windows 11, on the system runtime.
The RDNA 2 iGPU beside it (32.0.21042.62), the Arc B580 (32.0.101.9150) and WARP run the same containers right.
**Found by:** shaped-viewer's path tracer, whose escaped rays took the environment at full weight on native DXIL.
Four checks of `shaped-viewer-test` failed there, `sv - a surface's emission and an area light's nits are the same radiance` among them.

## What happens

A raygen traces in a loop and carries a bool, `reachable`, from one iteration's hit to the next.
Each of four rays hits the one triangle, whose closest hit says the segment after it is reachable, and the ray back escapes.
The escape stores 50 where it reads `not reachable` as false, and 100 where it reads it as true.
`reachable` is true, so every lane must store 50.

```
raygen writes `not reachable` as    closest hit         RX 9070 XT                   RDNA 2 iGPU, Arc B580, WARP
----------------------------------  ------------------  ---------------------------  ---------------------------
xor reachable, true                 traces a ray        wrong: {100, 100, 100, 100}  {50, 50, 50, 50}
icmp eq reachable, false            traces a ray        {50, 50, 50, 50}             {50, 50, 50, 50}
xor reachable, true                 traces nothing      {50, 50, 50, 50}             {50, 50, 50, 50}
```

`rg-xor.dxil` and `rg-icmp.dxil` differ in that one instruction.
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
DXC folds a `not` away into what consumes it, which is why HLSL compiled by DXC does not meet it.

## Reproducing it

    uv run run.py

It runs the three pipelines on the first adapter named AMD, Intel or NVIDIA, and on WARP.
It exits 1 when the AMD adapter runs the `xor` raygen wrong and both controls right, 0 when it runs all three right, and 2 when the run is inconclusive.
`repro.exe <library.dxil>... --adapter <substring>` runs one pipeline on a chosen adapter, which reaches a second AMD one.
`shader.sgl` is what the containers were written from, and `rg-xor.ll` and `rg-icmp.ll` are the two raygens' disassembly from `dxc -dumpbin`.

## What we do about it in the tree

EMIT-303: SGL's DXIL writes every `not` of a bool as `icmp eq b, false`, never as `xor b, true`, on every vendor.
`writer::negated_bool` in shaped-graphics-language's DXIL writer is the one place, and it names this directory.

## What to re-check after a driver update

Run `uv run run.py`.
Once it exits 0 on every AMD driver we care about, EMIT-303 may go, and `branch-ir-test.cc`'s test of it with it.

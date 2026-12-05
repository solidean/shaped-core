# AMD D3D12: a ray query against the null acceleration structure hangs the GPU

**Status:** reproduced standalone, for SGL's DXIL and DXC's alike; not yet filed.
Not worked around in shaped-core: the renderer on sg that met it binds a stand-in structure no ray meets where a frame has nothing to trace.

**Component:** AMD D3D12 drivers 32.0.32029.2010 (Adrenalin 26.11.2), Radeon RX 9070 XT (RDNA 4), and 32.0.21042.62, Radeon iGPU (RDNA 2).
26.11.2 (WHQL, 2026-11-18) was AMD's newest release on 2026-12-04, so the RX 9070 XT's results are on the newest driver.
The iGPU's 32.0.21042.62 is older than 26.11.2's build for it, 32.0.21045.29003, so its column is from an older driver.
Through sg, on the system runtime and the Agility SDK 1.620 alike.

**Found by:** two tests of a renderer on sg whose frames had no traced instance, each taking every GPU test after it down with `DXGI_ERROR_DEVICE_HUNG`.

## What happens

An acceleration-structure SRV whose `Location` is 0 is the null acceleration structure.
The DXR spec defines it, in "Additional SRV type": "For acceleration structure SRVs a GPUVA of `0` is well defined and forces a miss instead."
It names `RayQuery::TraceRayInline()` among the entry points that applies to.

In that renderer, a frame whose draws were all too small to trace bound exactly that.
DRED, on the system runtime, stopped the frame's command list at the dispatch of the first bounce's ray query, with every operation before it complete.
A second test hung the same way in a reference trace of an empty scene.
The dispatch just before it, against the same null structure, completed.

## The matrix

`repro.exe` runs one compute shader of 1024 lanes, each tracing and storing whether its ray hit; every lane must miss.
The shaders are seven shapes of the trace in `shader.sgl`, each compiled by SGL's DXIL writer (`sgl-*.dxil`) and by DXC from SGL's HLSL (`dxc-*.dxil`).
The structure is bound as sg binds it, an SRV in a descriptor table: either the null one, or a stand-in, one tiny triangle under instance mask 0.

| shader | the trace | stand-in, both AMD GPUs | null, RX 9070 XT | null, RDNA 2 iGPU |
|---|---|---|---|---|
| `opaque` | one query, `force_opaque`, no candidate loop | right | right | right |
| `first_hit` | one query, first hit, candidates decided by a callback, as shadow rays through cutouts | right | right | right |
| `closest` | one query, closest hit, candidates decided by a callback | right | right | right |
| `odd_rays` | `closest` with a zero direction, a NaN direction, a NaN origin and an infinite range by lane | right | right | right |
| `twice` | `closest` under mask 3, and a second query from its hit only if it hit | right | right | not run |
| `looped` | one query, inside a loop of up to four re-traces from where it hit | right | right | not run |
| `layered` | `twice` as a loop of up to four re-traces, the shape of a light's trace through layers of glass | right | **hangs** | **`sgl-`: hangs**, `dxc-`: not run |

Each cell holds for `sgl-` and `dxc-` alike, but where it says otherwise.
A hang is `DXGI_ERROR_DEVICE_HUNG` within the 10 s `repro.exe` waits, a TDR.

Against the null structure the first query misses, so `layered` leaves its loop before a second query runs.
What runs is `closest`'s query and a few branches, and `closest` alone is right: the second query's mere presence, never reached, is what hangs.
It must sit in a loop: `twice`, the same second query under a plain branch, is right.
And a query must come before the loop: `looped`, whose one query is the loop's, is right.
So `layered` is the smallest shape that hangs: one query, then a second inside a loop the first's miss leaves at once.
That points at the driver's shader compiler, not at the traversal of the null structure itself.

WARP, the system's 10.0.26100.9818, removes the device (`0x887A0005`) for every shape against the null structure, which the spec defines, and is right against the stand-in.
That is a WARP bug of its own, and WARP is no control here.

## Why it is not our bug

The input is one the spec defines: a null acceleration-structure SRV, created with a null resource and `Location` 0, and inline ray queries against it.
The stand-in column runs the same shaders through the same root signature and descriptor table, with only the SRV's location changed, and every lane is right.
`dxc-layered` hangs as `sgl-layered` does, though DXC rotates both loops and SGL writes them as plain `while` loops: SGL's DXIL writer is out of it.

## Files

| file | what it is |
|---|---|
| `repro.cc` | D3D12 alone: builds the stand-in where asked, binds the structure at `t0` and a uint per lane at `u1`, dispatches, waits 10 s |
| `run.py` | builds `repro.cc` with clang-cl, runs every shader against the stand-in, then against the null structure from the shape least likely to hang, and stops an adapter at its first hang; `--adapter` and `--shaders` narrow it |
| `shader.sgl` | the three entry points, from which `sgl emit --target dxil` wrote `sgl-*.dxil` and `--target hlsl-dx12` the `*.hlsl` |
| `*.hlsl` | SGL's HLSL of each entry point, the source of `dxc-*.dxil` (DXC 1.9.2609.5, `-T cs_6_6 -O3`) |
| `*.dxil` | the compiled containers, one entry point each |

## How to reproduce

**A reproducing run hangs the GPU into a TDR**: every program using the GPU sees its device reset.

    uv run run.py

Or one adapter and the shaders that matter: `uv run run.py --adapter "9070" --shaders sgl-layered`.
`repro.exe sgl-layered.dxil --null --adapter "9070"` is a single run, once `run.py` has built it.
Exit codes: 0 every lane missed, 1 the device hung or was removed, 2 a lane stored something else, 3 no such adapter, 4 the setup failed.

## What we do about it

Nothing in shaped-core yet: sg binds the null structure as the spec allows.
The renderer that met it never binds the null structure where it traces: with no traced instance it builds a TLAS of one tiny triangle under instance mask 0.
A caller that meets it does the same until `run.py` says otherwise.

## Before filing

Update to AMD's newest Adrenalin release and run `uv run run.py --adapter "9070" --shaders dxc-layered` there.
On 2026-12-04 that was 26.11.2, the RX 9070 XT's driver above, so the report may go as it is until a newer release ships.
The report packages `repro.cc`, `dxc-layered.dxil` and `layered.hlsl`, with the steps above.

## Re-check after a driver update

Run `uv run run.py`.
Once it exits 0 on every AMD driver we care about, a caller's stand-in may go, keyed to the drivers that still need it, or entirely.

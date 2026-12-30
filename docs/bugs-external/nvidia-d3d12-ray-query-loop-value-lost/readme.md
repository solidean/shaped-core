# NVIDIA D3D12: a value a raygen's candidate loop carries out reads 0 after a TraceRay

**Status:** fixed in the R620 driver branch, as NVIDIA announced, and not reproduced on 621.47; **worked around in SGL's emit** since 2dec0b48a (EMIT-295), measured on 2026-11-30.
**Filed:** NVIDIA bug 6880091, <https://developer.nvidia.com/bugs/6880091>, visible to the reporter's NVIDIA developer account.
**Re-tested:** not reproduced on 2026-12-04 on an RTX 5080 with driver 621.47 (UMD 32.0.16.2147): every variant kept the nearest t.
NVIDIA said in October 2026 that the fix ships with the R620 driver branch, and 621.47 is an R620 driver.
That held with the Vulkan SDK's DXC 1.9.0.5512 and with DXC 1.10.2611 alike, so the fix is the driver's, as announced.
EMIT-295 can be undone for R620 and later; older drivers still need it.
On dx12 SGL states `skip_procedural` in TraceRayInline's run-time flags, never among a query's constant ones, and the driver keeps the value.
That is a **workaround**, to be undone once a fixed driver is out.
The two tests of branch `jn/sgl-dxil-peeled-proceed` (in review) skip on NVIDIA dx12 by a known issue; with the workaround on main that skip is no longer needed.
**Affects:** NVIDIA D3D12 driver 610.88 (UMD 32.0.16.1088), GeForce RTX 5080, Windows 11 Pro build 26300; DXC 1.9.2602.24 and 1.9 (01b62ad47) alike, at `-O3` and `-Od`.
**Found by:** an SGL ray-tracing pipeline of a project built on shaped-core, whose raygen walks a query's candidates and then traces.
The two tests of `libs/graphics/shaped-graphics/tests/pipeline/ray-query-loop-test.cc` (that branch) fail there on dx12, by DXC's route and SGL's native DXIL alike.

## What happens

A ray generation shader steps an inline ray query through its candidates, carries a float derived from `CandidateTriangleRayT()` out of the loop, and then calls `TraceRay`.
After the loop that float reads **0.0**.
The candidate count carried by the same loop is right.
The candidate's t also reads right inside the loop: counting only the candidates whose t is above `t_min` still counts one.

```hlsl
RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
q.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);
uint n = 0;
float nearestT = 1.0e30;
while (q.Proceed())
{
    nearestT = min(nearestT, q.CandidateTriangleRayT());
    ++n;
}
TraceRay(scene, RAY_FLAG_NONE, 0xff, 0, 0, 0, ray2, p);
output[i] = float4(n, nearestT, p.value, 0);   // nearestT reads 0.0
```

The scene is one non-opaque quad at z = 1, crossed once by each of 64 × 64 rays, so every ray expects count 1, nearest t 1.0 and the miss's payload 2.

## The trigger

All three are needed.
Taking out any one makes the output right on the same GPU and driver:

1. `RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES` in the query's flags;
2. a `TraceRay` after the loop;
3. a value derived from `CandidateTriangleRayT()` carried out of the loop, where committing each candidate and reading `CommittedRayT()` after it is right.

| shader | RTX 5080, 610.88 | AMD Radeon iGPU, 32.0.21042.62 |
|---|---|---|
| `shader.hlsl` as is | **lost**, nearest t 0 | kept |
| … at `-Od` | **lost** | kept |
| … `NO_SKIP_PROCEDURAL`: `RayQuery<RAY_FLAG_NONE>` | kept | kept |
| … `SKIP_IN_TRACE`: `RayQuery<RAY_FLAG_NONE>`, the skip in `TraceRayInline`'s flags | kept | kept |
| … `NO_TRACERAY` | kept | kept |
| … `COMMITTED`: commit each candidate, read `CommittedRayT()` after the loop | kept | kept |

The loop's DXIL shape does not decide it.
DXC `-O3` peels the first `Proceed` from the loop above, so the candidate read and the continuing `Proceed` share one block, and it still fails.

### Why SGL is exposed

SGL adds `skip_procedural` itself to every candidates loop over a `.triangles` structure, since such a structure holds no box.
Before 2dec0b48a that was `AllocateRayQuery(512)` in its DXIL and `RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES>` in its HLSL for dx12.
So every SGL raygen with `for c in q.candidates` over triangles that carries a value out to a `trace` after it met condition 1 without asking for it.
The other two conditions are what the shader does.

## Why it is not our bug

The shader is plain HLSL with nothing of ours, compiled by stock DXC, signed, and accepted by the validator.
The same container is right on an AMD GPU in the same machine.
Each control differs from the failing shader by one flag or one statement, and each is right on the NVIDIA GPU.
The D3D12 debug layer reports nothing on either GPU.

## Tried

Each was measured on the RTX 5080, 610.88; each "loop" is the failing shader's with the change.

**Peeling the first `Proceed` (`if (q.Proceed()) { do { body } while (q.Proceed()); }`): not a fix.**
SGL's native DXIL took this shape behind a flag, and the GPU tests failed before and after alike:

| SGL raygen | dx12 native DXIL, plain `while` | dx12 native DXIL, peeled | dx12 by DXC | vulkan |
|---|---|---|---|---|
| `nearest` (plain body) | 64 of 64 wrong, t 0 | **64 of 64 wrong** | 64 of 64 wrong | right |
| `capped` (a `break` after the read) | 64 of 64 wrong | **64 of 64 wrong** | 64 of 64 wrong | right |

With control flow in the body (a `break`, a `continue`, a commit), the continuing `Proceed` cannot share a block with the read anyway.
The same body in HLSL, by DXC at `-O3` and `-Od`:

| loop body | NVIDIA |
|---|---|
| plain, which DXC peels into one block | **lost** |
| a cap on `n` that breaks or returns before the read | kept |
| the same cap after the read | **lost** |
| a branch on the candidate's t | **lost** |
| a `continue` on a value no iteration changes, before the read | **lost** |
| the value kept as integer bits, or in a local array at `-Od` | **lost** |
| a commit, and `CommittedRayT()` after the loop | kept |

**A hidden iteration counter tested ahead of the body: not reliable.**
`if (k == 0xffffffff) break; ++k;` first in the body keeps the plain body and the branch on t at `-O3` and `-Od`.
With a cap after the read as well, it still loses the value at `-O3`.

**Dropping the added `skip_procedural` on dx12: fixes every shape tested.**
With `RayQuery<RAY_FLAG_NONE>`, every body in the table above is right at `-O3` and `-Od`: the cap after the read, the branch on t, the `continue`, the integer bits, and the hidden counter with a cap.
It is kept as the candidate fix, should NVIDIA not fix the driver.
It changes what every dx12 candidates loop over triangles asks of the driver, so it is not done unasked.

## Reproducing it

    uv run run.py [--dxc <dxc.exe>] [--adapter <name substring>]

It builds `repro.cc` with clang-cl and compiles `shader.hlsl`'s variants with DXC 1.9: `--dxc`, else the `DXC` environment variable, else `dxc` on PATH.
`dxil.dll` must stand beside `dxcompiler.dll`, so the libraries are signed.
The Windows SDK 10.0.26100's DXC 1.8.2502.11 stops on this source with an internal error.
Each library runs in a process of its own, on the first adapter whose name holds `--adapter` (NVIDIA by default).
It exits 1 when the failing shader loses the value and every control keeps it, 0 when nothing is lost, and 2 when the run is inconclusive.
On the machine above:

```
candidate loop, then TraceRay    lost (ray (0, 0) wrote count 1, nearest t 0, traced 2) NVIDIA GeForce RTX 5080, driver 32.0.16.1088
the same at -Od                  lost (ray (0, 0) wrote count 1, nearest t 0, traced 2) NVIDIA GeForce RTX 5080, driver 32.0.16.1088
no skip-procedural flag          kept                                             NVIDIA GeForce RTX 5080, driver 32.0.16.1088
skip-procedural in the trace's   kept                                             NVIDIA GeForce RTX 5080, driver 32.0.16.1088
no TraceRay after the loop       kept                                             NVIDIA GeForce RTX 5080, driver 32.0.16.1088
committed, CommittedRayT after   kept                                             NVIDIA GeForce RTX 5080, driver 32.0.16.1088
REPRODUCED: the float carried out of the candidate loop reads 0 after the TraceRay
```

`--adapter AMD` on the same machine keeps every variant and exits 0.

## What we do about it

SGL's emit works around it on dx12 (EMIT-295, 2dec0b48a), on every vendor and driver, since the meaning is the same.
SGL's DXIL leaves `skip_procedural` out of `allocateRayQuery`'s and `allocateRayQuery2`'s constant flags and states it in `rayQuery_TraceRayInline`'s (`writer_query.cc`).
Its HLSL for dx12 leaves it out of the `RayQuery` template, and `TraceRayInline`'s flags state it already (`text_writer.cc`).
Vulkan, Metal and WebGPU are unchanged.
It is a **workaround**: once a fixed driver is out, the constant flag returns and EMIT-295 goes.
sg's `ray-query-carried-test.cc` runs the defect's shape with no skip, and passes on the RTX 5080 (610.88) and the AMD iGPU, dx12 and vulkan, both routes each.
It fails on NVIDIA dx12 without the workaround, 64 of 64 cells at t 0.
A project measured the workaround on its hybrid trace: its twin test exact, and no GPU time measurably changed.

Branch `jn/sgl-dxil-peeled-proceed` (in review) adds the known issue `nvidia-d3d12-ray-query-loop-value-lost` to sg's known_issues.cc, and skips the two tests of its `ray-query-loop-test.cc` by it.
With the workaround on main, that skip and the known issue are no longer needed once the branch lands.

## What to re-check

On a driver update, run `run.py` on an NVIDIA GPU.
Exit 0 means the driver is fixed: restore the constant flag (EMIT-295's two places), and `ray-query-carried-test` must still pass.
Then this entry and EMIT-295 retire.

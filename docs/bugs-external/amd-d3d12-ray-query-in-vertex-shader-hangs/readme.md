# AMD D3D12: inline ray queries in a vertex shader lose hits and hang the GPU, past 32 vertices in flight

**Status:** reproduced standalone and minimized, not yet filed.
Not worked around in shaped-core: SGL and sg let a vertex shader trace on every device.
A caller avoids it by tracing in a compute shader of its own, whose answers the vertex shader reads, as the renderer that found it now does.

**Component:** AMD D3D12 drivers 32.0.32029.2010, Radeon RX 9070 XT (RDNA 4), and 32.0.21042.62, Radeon iGPU (RDNA 2).

**Found by:** a renderer whose sprites traced a ray each in their vertex shader, which hung the RX 9070 XT every time.

## What happens

A vertex shader tracing one `RayQuery` a vertex answers right while a draw has 32 vertices or fewer.
From the 33rd on, with that draw's others still running, rays lose hits, and over a scene a little larger the GPU hangs: `DXGI_ERROR_DEVICE_HUNG`, a TDR.
In the renderer, DRED named the draw, and a page fault at an address within no allocation of the program's, live or freed.

## The smallest cases

One query a ray, `FORCE_OPAQUE` and `ACCEPT_FIRST_HIT_AND_END_SEARCH`, with no candidate loop, all on the RX 9070 XT:

| | instances | triangles | rays in the draw |
|---|---|---|---|
| **loses hits, 20 runs of 20** | 1 | 32 | 64 |
| **hangs** | 3 | 32 | 4096 |
| **hangs** | 3 | 256 | 256 |

`repro.exe`'s defaults are the first, which has never hung.

## The matrix

Every run compares the stage's answers with a compute shader's over the same rays and structure, in one command list.

**What decides it is how many vertices run together.**
4096 rays through one instance of 256 triangles, drawn so many at a time, each draw finished before the next:

| vertices a draw | RX 9070 XT, hits lost of 3497 | RDNA 2 iGPU |
|---|---|---|
| 16 | 0 | 0 |
| **32** | **0** | **0** |
| **33** | **27 to 33** | **27** |
| 64 | 365 to 405 | 372 to 386 |
| 4096 | 778 to 822 | not run |

Three instances, which hang in one draw, answer right 32 vertices at a time, 10 runs of 10, and so do 64.

**And the traversal must be deep enough**, 4096 rays in one draw, RX 9070 XT, 10 runs each:

| triangles | one instance | three instances |
|---|---|---|
| 1 | right | right |
| 2 | right | wrong in 2 |
| 3 | wrong in 6 | not run |
| 4 | wrong | wrong |
| 32 | wrong | **hangs** |

- **Hits are only ever lost**, none invented, in every run.
- **A pixel shader is right**: the same query there, 4096 rays, 10 runs each over 1 to 4331 instances on the RX 9070 XT, and 5 over one on the iGPU.
- **The query must run**: behind a constant that is 0 the vertex shader finishes, and answers right.

## Why it is not our bug

- D3D12 allows inline ray queries in every shader stage from raytracing tier 1.1 on, which the program checks.
- The query is one function, which DXC compiles into all three stages.
- The same rays through the same structure are right, or wrong, by how many vertices the draw has and nothing else.
- The debug layer has no message.
- WARP answers alike from every stage.

What it points at, though only AMD can confirm it: the traversal's stack.
A ray that never has to come back to a node needs none, and those are right.
Each wave of 32 vertices is right alone and wrong beside another, so waves in flight would share stack memory that should be their own,
and a node read from another's stack is a lost hit, or an address that does not exist.

## Files

| file | what it is |
|---|---|
| `repro.cc` | D3D12 alone: builds the scene, traces it from a compute shader and from the stage asked for, waits 10 s and counts the rays that disagree |
| `run.py` | builds it with clang-cl and runs the cases on every adapter and WARP |
| `shader.hlsl` | the compute, vertex and pixel shaders |
| `*.dxil` | them compiled: `dxc -T <stage>_6_6 -E <entry> -O3` |

## How to reproduce

    uv run run.py

It loses hits and has never hung.
**`uv run run.py --hang` hangs the GPU into a TDR**: every program using the GPU sees its device reset.

## Before filing

Check AMD's newest driver.

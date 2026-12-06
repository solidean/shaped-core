---
created: 2026-12-03
refs:
  - file: libs/graphics/shaped-viewer/shaders/tracer_pipeline.sgl
  - test: shaped-viewer-test
closed: 2026-12-03
resolution: fixed
---

# On AMD's RDNA 4 dx12 driver, SGL's native DXIL of the megakernel's path_trace renders four viewer checks wrong

Measured on 2026-12-03, AMD Radeon RX 9070 XT (RDNA 4), dx12 driver 26.11.2 (32.0.32029.2010), `relwithdebinfo-clang`; seen on the driver before it too.
`SC_GPU=amd uv run dev.py test shaped-viewer-test` fails four checks, the same values every run:
- a studio card reads 145.8 where 122 is meant (`tg::abs(value - 122.0f) <= 2.0f`);
- a quadric's traced red is 152.6 against the raster path's 111.1, hybrid deferred;
- restarting the megakernel's accumulation leaves noise 0.114 against 0.049 (roughness 0.4);
- a surface under an area light differs from one under the sky by 0.23, against 3% of 0.74.

The checks run off-thread, so nexus names whatever test was current; the values identify them.

Bisected by sending chosen entry points down the DXC route, each run with an empty blob cache:
- every entry on DXC's route passes, and none fails the four;
- `path_trace`, the megakernel's raygen in tracer_pipeline.sgl, alone on DXC's route passes;
- the misses, and the wavefront's stages, on DXC's route still fail the four.
So SGL's native DXIL of `path_trace` is what computes them wrong.
Its float floor changes nothing: compiled at `precise` or `ieee` it fails the same.
The same native DXIL runs right on the RDNA 2 iGPU beside it (driver 2026.04.17), and slib's real-shader test validates it.
Hypothesis: AMD's RDNA 4 compiler miscompiles a construct in that module; `amd-d3d12-negated-equality-branch-substitutes-constant` is the precedent, though its own repro runs right on this GPU.

A switch outside the blob cache's key reads whatever route a previous run cached, which hid the failure once.
Bisect with `LOCALAPPDATA` pointed at an empty directory per run.

Narrowed to one branch: the escape's MIS weight, `if b == 0 or not prev_nee_reachable`.
SGL wrote it as `br (or (icmp eq b, 0), (xor prev_nee_reachable, true))`, the flag a loop-carried `phi`, and the driver takes the weight-1 way where it must not.
Written as `b != 0 and prev_nee_reachable` with the ways swapped, the shape DXC writes, the sky reads 0.505228 as on DXC's route.
Reduced further, the fault is the `xor flag, true` itself, read as true where `flag` is true, once the pipeline's closest hit traces.
docs/bugs-external/amd-d3d12-raygen-negated-loop-bool-reads-true reproduces it standalone.
SGL's DXIL writer works around it by writing a bool's `not` as `icmp eq flag, false` (EMIT-303), and the whole binary passes on the 9070 XT.

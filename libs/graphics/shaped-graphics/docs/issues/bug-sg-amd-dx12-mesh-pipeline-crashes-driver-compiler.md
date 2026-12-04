---
created: 2026-12-02
refs:
  - file: libs/graphics/shaped-graphics/tests/pipeline/sgl-mesh-test.cc:305
  - test: shaped-graphics-test
---

# On AMD's dx12 driver, an SGL mesh stage's draw crashes the driver's compiler (amdxc64)

Measured on 2026-12-02, AMD Radeon RX 9070 XT, dx12 driver 32.0.21042.62, Agility SDK 620, `relwithdebinfo-clang`.
`SC_GPU=amd uv run dev.py test shaped-graphics-test` dies with an access violation inside `amdxc64` (AMD's shader compiler).
The faulting thread is in `sg::command_list::draw_mesh_tasks` (dx12_command_list.raster.cc:464), drawing an SGL mesh stage for sgl-mesh-test.cc:305.
It reproduced on three runs in a row, with DXC 1.9.2609 and with 1.9.2602.24 alike, so the DXC route's compiler is not the trigger.

A default run without `SC_GPU` also crashed once that day inside `amdvlk64`, AMD's vulkan compiler, creating a compute pipeline.
Not yet known whether that is the same fault on the other API.

Not reduced yet; the next step is docs/bugs-external's procedure: which mesh pipeline, by SGL's DXIL or by DXC's, and a standalone repro.

## Log

**2026-12-03: gone on AMD's driver 26.11.2 (32.0.32029.2010).**
Three whole-binary runs on the RX 9070 XT, dx12 and vulkan alike, drew every mesh stage without a fault.
The `amdvlk64` crash of the default run was the maximal-reconvergence compiler crash, a known issue of its own: docs/bugs-external/amd-vulkan-maximal-reconvergence-atomic-loops-crash-compiler.
Left open until a few more runs on 26.11.2 stay clean; closing it is `obsolete`.

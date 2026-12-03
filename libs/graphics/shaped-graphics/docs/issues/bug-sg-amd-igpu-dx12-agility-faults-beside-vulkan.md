---
created: 2026-12-03
refs:
  - file: docs/bugs-external/amd-d3d12-agility-descriptor-heap-read-4gib-high/readme.md
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_runtime.cc
---

# AMD's iGPU loses its dx12 device on the Agility SDK when a Vulkan device shares the process

Measured on 2026-12-03 on `AMD Radeon(TM) Graphics` (RDNA 2), D3D12 driver 32.0.21042.62, `relwithdebinfo-clang`.
`shaped-graphics-test` lost its dx12 device with `DXGI_ERROR_DEVICE_HUNG` in about half its runs.
DRED places the page fault 4 GiB above a live `sg CBV/SRV/UAV heap`, the heap's own descriptor with the high dword 2 instead of 1.
It needs the Agility SDK and Vulkan contexts in the same process: 7 of 14 runs of the backend fixtures, against 0 of 12 on the system runtime and 0 of 6 with dx12 alone.
The inline-transfer tests this issue first named were only in flight when it happened.

[The external entry](../../../../../docs/bugs-external/amd-d3d12-agility-descriptor-heap-read-4gib-high/readme.md) has the evidence and the matrix.
shaped-graphics keeps that driver on the system runtime, keyed to its version; with that, the backend fixtures ran 0 of 6 hung.

Open for the standalone reduction: the entry's harness reproduces the heap layout, two contexts on one device and Vulkan descriptor buffers beside them, and runs clean.
Next: bring more of the test binary's GPU work into the harness, raster and ray tracing first, or bisect the test binary's Vulkan side by test file.

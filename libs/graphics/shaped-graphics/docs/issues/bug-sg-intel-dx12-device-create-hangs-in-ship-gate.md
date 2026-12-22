---
created: 2026-12-02
refs:
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_context.create.cc:640
  - test: sv raster_bound - a bound layer draws the Cornell box with pulled draws on a device without primitive_index
---

# D3D12CreateDevice once hung inside Intel's dx12 driver, under a full ship gate

Measured once, on 2026-12-02, Intel Arc B580, `relwithdebinfo-clang`, in a `dev.py ship` gate running eight test binaries side by side.
shaped-viewer-test's watchdog fired after 90 s without test progress, awaiting "sv raster_bound - a bound layer draws the Cornell box with pulled draws on a device without primitive_index".
One thread sat in `sg.context.create`: `sg::create_dx12_context` (dx12_context.create.cc:640) in `D3D12CreateDevice`, down into `igd12um64xe2.dll`.
The rerun passed, and shaped-graphics-test passed beside it in the same gate.

Hypothesis, unverified: the device-creation deadlock beside pending GPU work that AMD and NVIDIA show,
docs/bugs-external/nvidia-device-create-vs-pending-wait-deadlock and amd-vulkan-instance-create-hangs-beside-pending-wait, on Intel's dx12 driver.
Not yet reduced; the report and minidump were kept under the build's `crashes/incoming/shaped-viewer-test-20261202-143642-53360.*`.

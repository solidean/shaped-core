---
created: 2026-10-17
refs:
  - file: libs/graphics/shaped-graphics/docs/concepts/acceleration-structures.md
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/raytracing/acceleration_structure.hh
---

# Acceleration structures: what is still open

See [concepts/acceleration-structures.md](../concepts/acceleration-structures.md).
A BLAS is placed and refit in place (`refit_blas`) on every backend, and compacted (`compact_blas`) on dx12 and vulkan.
What is open is metal's compaction, refitting a TLAS, and the refit's own gaps below.

- [feat-sg-metal-acceleration-structure-compaction](feat-sg-metal-acceleration-structure-compaction.md): metal compacts natively, and sg's metal backend reports no compacted size yet.
- Metal's `refitAccelerationStructure` also refits into a separate structure, as DXR and Vulkan do; sg refits in place alone.

The refit's open pieces:

- [feat-sg-webgpu-refit-kernel](feat-sg-webgpu-refit-kernel.md): webgpu rebuilds into the region, where a refit kernel would keep its sorted order.
- [feat-sg-refit-software-trace](feat-sg-refit-software-trace.md): a BLAS built with `software_trace` cannot be refit.
- [feat-sg-stale-tlas-at-submit](feat-sg-stale-tlas-at-submit.md): the stale-TLAS check is exact within a list alone.
- [feat-sg-refit-under-partitioned-tlas](feat-sg-refit-under-partitioned-tlas.md): a partitioned tlas records no updatable BLASes.

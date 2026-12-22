---
created: 2026-12-08
priority: someday
parent: epic-sg-acceleration-structure-gaps
refs:
  - file: libs/graphics/shaped-graphics/backends/webgpu/src/shaped-graphics/backends/webgpu/webgpu_raytracing.cc
---

# A true refit kernel for webgpu's polyfill

webgpu's refit_blas records the build again into the BLAS's own region: the sort, the leaves and every level of boxes.
A refit kernel would keep the sorted order and the topology, and recompute only the boxes, leaves first and each level after.
It traces worse the further the pose strays, as a native refit does, and costs less GPU time than the sort.
Decision D4 of docs/plans/blas-refit.plan.md chose the rebuild for now.

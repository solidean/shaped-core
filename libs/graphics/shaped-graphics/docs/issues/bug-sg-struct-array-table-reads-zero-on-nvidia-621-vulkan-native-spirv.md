---
created: 2026-12-03
priority: next
refs:
  - file: libs/graphics/shaped-graphics/tests/compute/compute-struct-arrays-test.cc
  - test: "*an SGL table of structs keeps each field at a run-time index*"
  - file: docs/bugs-external/nvidia-vulkan-vec3-struct-array-composite-misplaced/readme.md
---

# NVIDIA's vulkan misreads an SGL table of structs with a float3 through SGL's own SPIR-V

NVIDIA's vulkan driver after 610.88 lays out an array of `struct { float3; float }` written whole otherwise than a run-time index reads it.
It is reduced to a standalone repro, [nvidia-vulkan-vec3-struct-array-composite-misplaced](../../../../../docs/bugs-external/nvidia-vulkan-vec3-struct-array-composite-misplaced/readme.md),
seen on 617.14 and 621.47; SGL's SPIR-V is valid, and DXC's passes only because it stores element by element.
The table test skips through sg's known issue of the same name, and the variable and workgroup-memory test still runs everywhere.

## Open

- File it with NVIDIA, on its newest release, with the repro.
- Whether SGL works around it, which a program's table of such structs needs on these drivers: one store per row in place of the whole-array write.
  Only where sg reports the bug, as `nonuniform_atomic_workaround` is reported, and only for an array whose element holds a `float3` with a scalar after it.
  Every other array keeps its initializer.

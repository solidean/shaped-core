---
created: 2026-12-03
priority: next
refs:
  - file: libs/graphics/shaped-graphics/tests/compute/compute-struct-arrays-test.cc
  - test: "*an SGL table of structs keeps each field at a run-time index*"
  - file: docs/bugs-external/nvidia-vulkan-vec3-struct-array-composite-misplaced/readme.md
---

# NVIDIA's vulkan misreads a table of structs with a float3 written whole: file it with NVIDIA

NVIDIA's vulkan driver after 610.88 lays out an array of `struct { float3; float }` written whole otherwise than a run-time index reads it.
It is reduced to a standalone repro, [nvidia-vulkan-vec3-struct-array-composite-misplaced](../../../../../docs/bugs-external/nvidia-vulkan-vec3-struct-array-composite-misplaced/readme.md),
seen on 617.14 and 621.47; SGL's SPIR-V is valid, and DXC's passes only because it stores element by element.
SGL's SPIR-V writes such a table a row at a time where sg reports `float3_table_workaround`, its EMIT-307, so the table test runs everywhere.

## Open

- File it with NVIDIA, on its newest release, with the repro.

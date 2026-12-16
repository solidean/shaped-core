---
created: 2026-12-09
parent: epic-sg-acceleration-structure-gaps
refs:
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_command_list.hh
  - symbol: sg::command_list_raytracing_scope::compact_blas
claimed-by: Julius Nehring-Wirxel
claimed-at: 2026-12-16T14:11Z
---

# Acceleration structure compaction on metal

`compact_blas` runs on dx12 and vulkan; sg's metal backend overrides neither of its hooks, so a BLAS there reports no compacted size and a caller never compacts.
Metal compacts natively, without the build-time opt-in: `MTL4::ComputeCommandEncoder` carries `writeCompactedAccelerationStructureSize` and `copyAndCompactAccelerationStructure`.
`raytracing_write_compacted_size` writes the size into a buffer the scope downloads, and `raytracing_compact_blas` copies into storage of that size, as the dx12 and vulkan overrides do.
The compaction tests in `tests/pipeline/refit-test.cc` skip on metal until then.

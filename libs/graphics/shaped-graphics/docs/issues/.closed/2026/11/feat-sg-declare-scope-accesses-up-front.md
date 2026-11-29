---
created: 2026-10-17
tags: [vulkan, metal]
refs:
  - file: libs/graphics/shaped-graphics/docs/concepts/barriers.md
  - file: libs/graphics/shaped-graphics/tests/barrier/footprint-barrier-test.cc
  - file: libs/graphics/shaped-graphics/tests/compute/compute-texture-test.cc
  - symbol: resource_access_state::flush
  - symbol: render_pass_split_warnings
  - symbol: prepare_group
closed: 2026-11-29
resolution: fixed
---

# Declaring a scope's accesses up front, so their barriers land outside it

A backend cannot always emit a barrier inside a rendering scope: vulkan never can, and metal cannot for a fragment-stage source.
Each one found only at its draw suspends the scope, stores and reloads every target, and warns once per context (`ctx.metrics.render_pass_split_warnings`).

**It landed as preparing the scope**: `cmd.raster.prepare_group(pipeline, index, group)`, `prepare_indirect_args`, `prepare_vertex_buffers` and `prepare_index_buffer`.
Each tracks before the scope what its draws will touch, inferred as the draw infers it, so sg still has no public `declare_access`.
The next barrier batch flushes them, the scope's opening at the latest.
Raster array declarations may be made before the scope too, and preparing a group applies them; they still end when that scope closes.
dx12 and vulkan do all of it; metal prepares no array yet ([feat-sg-metal-prepare-binding-arrays](../../../feat-sg-metal-prepare-binding-arrays.md)), and webgpu needs nothing.

**`cmd.ensure_layout` is not that declaration, and must not be used as one.**
It declares no access, so its barrier has an empty destination and the tracker drops the write before it.
[bug-sg-pure-layout-transition-empty-scope](../../../bug-sg-pure-layout-transition-empty-scope.md) is the same empty scope seen from the transfer side.

**The tracker lost the read a pure layout transition was made for**, so a second read in that layout paid a barrier again, which inside a scope was a split of its own.
`access_state-test` pins the fix.

What it moved:

- `draw-params-test`'s culling, `footprint-barrier-test` and `compute-texture-test` prepare, and assert no split.
- sr's mipmap and blit routines prepare their sources, and imgui's and slug's prepare their geometry.
  Their atlas updates still split: [perf-sr-routine-atlas-update-splits-scope](../../../../../../shaped-rendering/docs/issues/perf-sr-routine-atlas-update-splits-scope.md).
- sv's raster routine declares its tables and prepares every scope, so `backend-agreement-test` allows no split any more.

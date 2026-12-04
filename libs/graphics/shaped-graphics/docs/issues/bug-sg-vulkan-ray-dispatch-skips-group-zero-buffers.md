---
created: 2026-11-29
refs:
  - test: "sg - an SGL ray-tracing pipeline's raygen, closest hit and miss each report a failed assert"
  - file: libs/graphics/shaped-graphics/backends/vulkan/src/shaped-graphics/backends/vulkan/vulkan_command_list.compute.cc
claimed-by: Claude (for Philip Trettner)
claimed-at: 2026-12-04T08:12Z
---

# A vulkan ray dispatch never waits on the uploads of the buffers its first binding group holds

Measured on Windows, relwithdebinfo-clang, an Intel Arc B580, on 2026-11-29, with a temporary trace of the upload values each list waits on at submit.

The test above binds `traced` (the TLAS, `hits`, `ids`) as group 0 and `tallies` (`counts`) as group 1, then dispatches rays.
At submit its list waited on the uploads of the BLAS input, the debug window and `counts`, and on none for `hits` or `ids`.
That held in a passing run as well as a failing one, and `counts` may be there only because the test also downloads it.

Hypothesis, not checked: `declare_group_accesses` finds no access for group 0's buffers in the ray-tracing pipeline's footprint, so they are never tracked.
If so, nothing orders a ray dispatch after a pending upload into those buffers, nor holds them for it, nor puts a barrier before their writes.
The test passes because their zero-fill lands long before the trace; a larger or later upload would not.
A dispatch-time trace of which bindings `sg::access_at` returns for a ray-tracing pipeline would decide it.

## Not a bug (2026-12-04)

`asserted_path` never touches `hits` or `ids`: its raygen, closest hit and miss reach `traced.world` and `tallies.counts` alone.
SGL's exact footprint calls both slots untouched, so no wait and no barrier on them is right, and is what makes an unused binding free.
A pipeline that does write them, `path`, declares them: "sg - an inline upload between two ray dispatches into a buffer of their first group is ordered between them" pins it on every backend.

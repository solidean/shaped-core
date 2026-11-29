---
created: 2026-10-17
parent: epic-sg-raster-gaps
refs:
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/command_list
  - symbol: dispatch_groups_indirect
  - symbol: draw_indexed_indirect_count
closed: 2026-11-29
resolution: fixed
---

# Indirect draws

**Indexed indirect draws landed** as `draw_indexed_indirect(args, first, count)`, with a count the CPU knows.
One `ExecuteIndirect` on dx12; one draw per record on metal and webgpu.

**A GPU-written count landed** as `draw_indexed_indirect_count(args, count, max_count, first, count_index)`, behind `sg::feature::indirect_draw_count`.
dx12 has it on every device, as `ExecuteIndirect`'s count buffer, and vulkan where the device has both `drawIndirectCount` and `multiDrawIndirect`.
**WebGPU has no such count, and sg emulates none.**
A readback costs a frame of latency, and drawing the most with the rest zeroed costs a draw per record there anyway; either is the caller's choice to make, not one to hide.
Metal can run a range the GPU wrote, but only from an indirect command buffer: [feat-sg-metal-indirect-draw-count](../../../feat-sg-metal-indirect-draw-count.md).

**Vulkan takes many records in one call** wherever the device has `multiDrawIndirect`, which creation now enables, for indexed and mesh draws alike.

**Non-indexed `draw_indirect` is declined until a use indexing would not serve.**
Geometry a vertex shader builds from `@vertex_index` alone draws indexed too, from one small index buffer repeating its pattern.
That index buffer is what lets the GPU shade a vertex several triangles share once: a seven-vertex grass blade of five triangles shades about 7 vertices indexed and 15 not.

**A culling pass before the draw splits the scope on vulkan**, since the barrier for the count and the records is found only at the draw.
That is [feat-sg-declare-scope-accesses-up-front](../../../feat-sg-declare-scope-accesses-up-front.md)'s, not this issue's.

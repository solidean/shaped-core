---
created: 2026-11-29
parent: epic-sg-raster-gaps
refs:
  - symbol: draw_indexed_indirect_count
  - file: libs/graphics/shaped-graphics/backends/metal/src/shaped-graphics/backends/metal/metal_command_list.cc
  - issue: feat-sg-indirect-draws
  - issue: feat-sg-device-generated-commands
closed: 2026-12-16
resolution: fixed
---

# A GPU-written indirect draw count on metal, through an indirect command buffer

`draw_indexed_indirect_count` runs on dx12 and vulkan; metal reports `sg::feature::indirect_draw_count` unsupported.

**Metal has no draw call taking a count buffer**, but it can run a range of an indirect command buffer that the GPU wrote.
`executeCommandsInBuffer:indirectBuffer:indirectBufferOffset:` reads that range, an `MTLIndirectCommandBufferExecutionRange`, from a buffer when it runs.

So the backend would:

- **Encode the records into an indirect command buffer**, with a compute pass of its own reading `sg::draw_indexed_args` and writing one indexed draw a record.
  Metal's `drawIndexedPrimitives` takes the index buffer per command, so the encoding needs the bound index buffer and its format.
- **Inherit everything else from the encoder**: the pipeline state and the bound buffers, so the commands carry the draw's parameters alone.
- **Turn the count into an execution range**, `{location = 0, length = min(count, max_count)}`, in the same pass, and execute from it.

What is open:

- The indirect command buffer is per draw and sized to `max_count`; whether to pool them, and where they live across an epoch.
- Whether inheriting the bound buffers covers argument buffers and the bindings sg's metal backend binds, which needs checking against its binding model.
- It needs a Mac to develop and test on.

[feat-sg-device-generated-commands](../../../feat-sg-device-generated-commands.md) wants indirect command buffers on metal too, there with a pipeline per command, so the two may share the encoding.

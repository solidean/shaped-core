# Indirect draws

**An indirect draw reads its parameters from a buffer when it runs, so a pass on the GPU decides what draws, with no readback.**
There are three, each reading tightly packed records from a buffer of `buffer_usage::indirect_command_buffer`:

| call | record | how many run |
|---|---|---|
| `draw_indexed_indirect` | `sg::draw_indexed_args`, 20 bytes | a count the CPU names |
| `draw_indexed_indirect_count` | the same | a count the GPU wrote, at most `max_count` |
| `draw_mesh_tasks_indirect` | `sg::dispatch_args`, 12 bytes | a count the CPU names |

The first two differ in who drops a culled draw.
With a CPU count the culling pass leaves each draw its record and gives a rejected one an `instance_count` of 0.
With a GPU count it writes the kept records densely and counts them, and the rest of the buffer is never read.

**Records draw in buffer order on every backend, the metal lowering included.**
What order a culling pass wrote them in is the pass's affair: an atomic append may write them in a different order each run.

## What each call becomes

| backend | `draw_indexed_indirect` | `draw_indexed_indirect_count` |
|---|---|---|
| dx12 | one `ExecuteIndirect` | one `ExecuteIndirect` with its count buffer |
| vulkan | `vkCmdDrawIndexedIndirect`, one call with `multiDrawIndirect` | `vkCmdDrawIndexedIndirectCount` |
| metal | a `drawIndexedPrimitives` a record | **lowered**, as below |
| webgpu | a `drawIndexedIndirect` a record | none, and sg emulates none |

`sg::feature::indirect_draw_count` says whether the context has the count.
On vulkan `max_count` must not exceed the device's `maxDrawIndirectCount`, since a count spans one call.
Only metal's count is a lowering: the call is one command on dx12 and vulkan, and several with memory of their own on metal.

## The GPU count on metal

**Metal has no draw that takes a count buffer, nor one that takes more than one record.**
What it has is the indirect command buffer, an opaque array of encoded commands a shader may write,
and `executeCommandsInBuffer:indirectBuffer:`, which runs a range of one that it reads from a buffer.
The backend builds the count from those two, inside the caller's pass and with no change to the caller's shaders.

For a `max_count` of at most 16384 it records:

1. **An encoding draw** of the backend's own, rasterization off, one vertex a record.
   Each vertex below the count turns its record into a command, and vertex 0 writes the range `{0, min(count, max_count)}`.
2. **A barrier** after the vertex stage.
3. **The execution** of that range, under the caller's pipeline, bindings and raster state, which the commands inherit.

It is a draw and not a dispatch because a dispatch would end the render pass and reopen it.

### More records than one buffer holds

**A `max_count` above 16384 runs in chunks of 16384, one after the other through the same command buffer.**

1. One planning draw, one vertex a chunk, reads the count and writes each chunk's range and the arguments of its encoding draw.
2. For each chunk: a barrier, its encoding draw, run indirectly, a barrier, and its execution.

The CPU records every chunk `max_count` could need, since it does not know the count.
A chunk past the count has an encoding draw of no vertices and an empty range.

**The barrier ahead of each encoding draw is what makes reusing the buffer correct.**
It holds the encoding until the vertex stages of the commands already in the buffer are done, and no later stage reads a command.
Apple documents no rule for rewriting an indirect command buffer within a pass, so this rests on that reasoning and on a test:
"sg - an indirect draw count runs thousands of records, every one up to the count and none past it" draws three chunks, and fails without the barrier.

### What it costs

**A command takes about 700 bytes, drawn or not, where its record takes 20.**
Metal sizes a command to hold a draw and all the state it could carry.
Inheriting the pipeline and every buffer is already the cheapest form: a command with a pipeline of its own takes 972 bytes.

So the memory is bounded rather than proportional to `max_count`:

- **A command buffer holds at most 16384 commands**, about 11 MB.
- **A render encoder leases one for all its counted draws**, each encoding over the one before, so a frame holds about one a pass and not one a draw.
  A draw needing more commands than the lease holds takes a larger one, which the draws after it share.
- **The buffers are pooled by capacity**, a power of two from 64, return once their epoch retired, and stay resident until shutdown.

**Measured on an M5 Max**, 2000 draws run of a `max_count` of 65536, CPU to record and GPU to run:

| approach | CPU | GPU | memory |
|---|---|---|---|
| an indirect draw a record, the rejected ones empty | 2.64 ms | 3.73 ms | 22 MB |
| one command buffer of `max_count` | 0.01 ms | 0.14 ms | 43.5 MB |
| chunks of 16384, as sg does | 0.01 ms | 0.17 ms | 10.9 MB |
| chunks of 4096 | 0.02 ms | 0.28 ms | 2.7 MB |

A draw a record is no way around the memory either: each takes about 350 bytes of the command allocator's.

**`max_count` is close to free up to 16384, and cheap but not free past it**, so a caller that can bound its count tighter should.

### A static sampler in the pipeline layout

**Metal refuses an indirect command buffer under a pipeline whose stages take a sampler from the argument table**,
which is where the backend binds a `pipeline_layout_description::static_samplers`.
Such a draw takes another path, which draws the same and costs far more:
the encoding copies the records the count runs, blanks the rest, and the list records one indirect draw for each of the `max_count` records.
Its cost is the table's first row, in proportion to `max_count` and not to the count.

A sampler in a binding group arrives in the group's argument buffer and keeps the fast path, so a pipeline drawn by a GPU count holds its samplers there.

## See also

- [raster pipeline](raster-pipeline.md) — the scope these draws are recorded in.
- [barriers](barriers.md) — how the records and the count are tracked, at `draw_indirect`.
- [mesh polyfill](mesh-polyfill.md#an-indirect-draw) — what an indirect mesh draw becomes where the device has no mesh stage.
- [the metal backend's readme](../../backends/metal/readme.md) — the binding slots the encoding draw borrows.
- [feat-sg-device-generated-commands](../issues/feat-sg-device-generated-commands.md) — records that change the pipeline too.

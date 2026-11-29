---
created: 2026-11-29
refs:
  - test: "sg - an SGL ray-tracing pipeline's raygen, closest hit and miss each report a failed assert"
  - test: "sg vulkan - the list that reuses a dropped list's pool traces the BLAS it builds"
  - file: libs/graphics/shaped-graphics/backends/vulkan/src/shaped-graphics/backends/vulkan/vulkan_command_list.cc
closed: 2026-11-29
resolution: fixed
---

# The vulkan ray-tracing assert test's rays all miss when it runs right after a dropped list

Measured on Windows, relwithdebinfo-clang, an Intel Arc B580, on 2026-11-29.

The test above failed in `sg vulkan native-spirv backend` about one run in four after 458392ca5.
Either every ray missed, so no closest hit ran, or a raygen counted 192 launches of 64; once the device leaked 90 objects.

**Cause: Intel's driver, reduced to plain Vulkan in docs/bugs-external/intel-vulkan-reset-while-recording-corrupts-next-recording.**
A dropped list went back to the pool set still recording, and what it referenced was destroyed before the pool was reset.
The next list recorded into that pool then built an empty BLAS, or lost the device.

458392ca5 only exposed it: its new test changed the seeded shuffle, which put the assert test right after `acceleration-structure builds validate their inputs`.
That test drops a list holding a BLAS build, and the free pools are reused last in, first out.

How it was cut down:
- the failing seed, with every earlier test skipped through an env-gated `SKIP`, left six that each had to run;
- those six as straight-line steps in one test reproduced it every time, and cutting them left three: an empty submit, a dropped BLAS build, an epoch advance;
- tracing pool reuse showed the trace's list took the dropped list's pool;
- ending a dropped list's command buffer, or destroying its pool, cured it, and resetting the pool at drop did not.

Fixed by ending the command buffer at drop, a rendering scope it left open closed first.
The regression test fails without the end (`0 == 32`) and passes with it.

Ruled out on the way, measured: upload ordering, since every copy was submitted and its value reached before the list.
So were the async upload windows, transient build scratch, completion-group recycling, the transfers' queue family, and the order of a list's submits.

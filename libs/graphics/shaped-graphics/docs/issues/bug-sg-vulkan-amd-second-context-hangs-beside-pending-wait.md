---
created: 2026-12-01
refs:
  - test: sg vulkan - a device create waits for a stream a submitted list is waiting on
  - file: docs/bugs-external/amd-vulkan-instance-create-hangs-beside-pending-wait/readme.md
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/context/known_issues.cc
claimed-by: Claude (for Philip Trettner)
claimed-at: 2026-12-01T10:24Z
---

# AMD's vulkan driver hangs a second context's creation beside a pending stream wait; not reduced

On an AMD Radeon iGPU (RDNA 2) with AMD's proprietary Vulkan driver 2.0.353, the test above hangs every run, alone or in its binary.
The second context's thread stops in `vkCreateInstance`, in a kernel escape under the iGPU driver's `amdvlk64.dll`, and the process cannot be terminated until a reboot.
Measured on 2026-12-01; [the external entry](../../../../../docs/bugs-external/amd-vulkan-instance-create-hangs-beside-pending-wait/readme.md) has the evidence.

Five standalone variants of the NVIDIA entry's repro did not hang, so what sg's first context adds is the open question.
The test skips through the known issue of the same name until it is reduced.
What is left: reduce it to a standalone repro, file it with AMD, and decide whether sg's `device_driver_barrier` must also cover instance creation on that driver.
Each attempt that hangs leaves a process only a reboot clears, so attempts are best batched right before one.

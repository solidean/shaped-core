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

On an AMD Radeon iGPU (RDNA 2) with AMD's proprietary Vulkan driver 2.0.353, the test above hung every run, alone or in its binary.
The second context's thread stopped in `vkCreateInstance`, and the process could not be terminated until a reboot.

Reduced on 2026-12-01: `vkCreateInstance` deadlocks against a queued wait-before-signal that has a command buffer behind it.
A wait with no work behind it does not trigger it, which is why the first five standalone variants never hung.
Device creation, instance destruction and the instance-level enumerations are safe; so is instance creation once the signal is submitted.
[The external entry](../../../../../docs/bugs-external/amd-vulkan-instance-create-hangs-beside-pending-wait/readme.md) has the repro and the matrix.

Fixed in sg: both of the vulkan backend's instance creations run inside `device_driver_barrier`, which waits for exactly that state.
The test runs again on the iGPU, without a skip, and passes.

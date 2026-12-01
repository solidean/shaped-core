# AMD Vulkan: a second context's instance creation never returns while the first device has a wait pending

**Status:** not reduced to a standalone repro; reproduced in shaped-graphics' own test, every run; not yet filed upstream.
**Affects:** an AMD Radeon iGPU (RDNA 2), AMD's proprietary Vulkan driver 2.0.353 (2026.04.17), Windows 11.
The same test passes on the Intel Arc B580's Vulkan driver.
**Found by:** `sg vulkan - a device create waits for a stream a submitted list is waiting on`, the first time a run was moved onto the iGPU with `SC_GPU`; measured on 2026-12-01.

## What happens

The test is the guard for [nvidia-device-create-vs-pending-wait-deadlock](../nvidia-device-create-vs-pending-wait-deadlock/readme.md).
A context's queue waits on a timeline value that only a stream's source can release.
A second thread then creates a second context, and the test releases the source once that thread is inside sg's `device_driver_barrier`.

On the AMD iGPU the second thread never reaches the barrier.
It stops inside `vkCreateInstance`, in a kernel escape (`NtGdiDdDDIEscape`) under the iGPU driver's `amdvlk64.dll` (`u0390451.inf`), beneath its `vk_icdNegotiateLoaderICDInterfaceVersion`.
The test waits for the barrier, the barrier is never raised, and the source is never released: three runs out of three, the test alone or in its binary.

**The process cannot be terminated afterwards.**
A forced stop leaves one thread in a kernel `Executive` wait, and the process stays until the next reboot.
No display-driver reset or error is logged, and every adapter still creates devices beside it.

## What the standalone attempts ruled out

[nvidia-device-create-vs-pending-wait-deadlock](../nvidia-device-create-vs-pending-wait-deadlock/readme.md)'s `repro.cc`, extended, on the same iGPU and driver.
The second thread creates its instance and device in 10 to 150 ms in each, and the wait is released 3 s later:

| variant | result |
|---|---|
| a pending wait on the universal queue, a second device on the same instance | ok |
| the same, the second thread making its own instance first | ok |
| the same with the validation layer | ok |
| the same with another thread blocked in `vkWaitSemaphores` on the waited value | ok |
| the pending wait on a transfer-only queue family instead | ok |

So a pending wait-before-signal alone does not stop AMD's instance creation, unlike NVIDIA's device creation.
sg's first context carries more than these: descriptor buffers, sync validation, transfer actors and their host waits, and its readback.
Which of them the driver needs is the open question, and each attempt in sg leaves a process only a reboot clears.

## What we do about it

The one test skips on AMD's proprietary Vulkan driver through the known issue of this name, in shaped-graphics' `known_issues.cc`.
Nothing else in sg is changed: a process of ours on that driver that creates a Vulkan context while a stream withholds a waited value may hang the same way.

## Re-check when

AMD ships a Vulkan driver after 2.0.353, or the reduction finds the trigger.
`uv run dev.py test --known-issues "a device create waits for a stream"` with `SC_GPU=Radeon(TM)` runs the test anyway, and leaves an unkillable process where the bug remains.

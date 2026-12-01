# AMD Vulkan: vkCreateInstance deadlocks against a pending wait-before-signal with work behind it

**Status:** open, reproduced standalone, not yet filed upstream, worked around in shaped-graphics; measured on 2026-12-01.
**Affects:** an AMD Radeon iGPU (RDNA 2), AMD's proprietary Vulkan driver 2.0.353 (2026.04.17), Windows 11.
**Found by:** `sg vulkan - a device create waits for a stream a submitted list is waiting on`, the first time a run was moved onto the iGPU with `SC_GPU`.

## What happens

A device's queue holds a submission that waits on a timeline value nobody has signalled yet, and carries work.
That is legal Vulkan, and it is what an engine does when a list waits on a transfer another thread submits later.
While it is pending, another thread calls `vkCreateInstance`.

`vkCreateInstance` never returns, and nothing can signal the value any more: a queue submit that would signal it never returns either.
The creating thread sits in a kernel escape (`NtGdiDdDDIEscape`) under the driver's `amdvlk64.dll`, beneath its `vk_icdNegotiateLoaderICDInterfaceVersion`.
**The process cannot be terminated afterwards**: one thread stays in a kernel `Executive` wait until the next reboot, holding the executable open.
No display-driver reset or error is logged, and every adapter still creates devices beside it.

It is the shape of [nvidia-device-create-vs-pending-wait-deadlock](../nvidia-device-create-vs-pending-wait-deadlock/readme.md), with instance creation in place of NVIDIA's device creation.

## The trigger

`repro.cc` is `<vulkan/vulkan.h>` and the C++ standard library.
Device A is on the iGPU; the second thread starts about 150 ms after the wait is queued, and the signal is submitted 3 s later.

| case | result |
|---|---|
| the wait alone, nobody creates anything | ok |
| a wait with **no work** behind it, a second instance | ok, created in 10 to 150 ms |
| a wait with work, a second **device** on the same instance | ok, created in 5 ms |
| a wait with work, only `vkEnumerateInstanceExtensionProperties` and `...LayerProperties` | ok |
| a wait with work, `vkDestroyInstance` of an instance made earlier | ok |
| a wait with work, the signal **submitted before** the second instance is created | ok |
| a wait with work on the **Intel Arc B580** instead, a second instance | ok |
| **a wait with work, a second instance** | **HUNG**: no instance, and the signal's `vkQueueSubmit` never returns |

So the bug needs exactly two things:

- **A queued wait-before-signal with a command buffer behind it.** A submission of the wait alone, with no command buffer, does not trigger it.
- **`vkCreateInstance` while that wait is unmatched.** Device creation, instance destruction and the instance-level enumerations do not; once the signal is submitted, instance creation is safe again.

The validation layer, a host thread blocked in `vkWaitSemaphores`, and the wait sitting on a transfer-only queue were tried without work behind the wait, and change nothing there.

## Why it is not our bug

`repro.cc` uses nothing beyond the Vulkan loader, and every step is legal Vulkan.
Two threads each make one driver call, and neither returns.
The same program on Intel's driver, and on this driver with the signal submitted first, finishes in under 250 ms.

## Reproducing it

    uv run run.py [--device N] [--vulkan-sdk <dir>]

It builds `repro.cc` with clang-cl into one stable directory under the temp folder, runs the three controls, then the case.
`--device` is the physical device in the loader's order; by default the first AMD one reporting Vulkan 1.4 or newer.
On the machine above that is the iGPU under its current driver, rather than the RX 580's older driver, which lists the iGPU a second time.
It exits 1 when the case hangs and every control finishes, and 0 when the case finishes.
**Each run that reproduces leaves one process only a reboot clears**, and `run.py` never waits on it past its deadline.

## What we do about it

**sg's vulkan backend creates its instances inside its `device_driver_barrier`**, which already kept device creation and teardown clear of NVIDIA's deadlock.
The barrier holds new wait-before-signal back and waits until every queued one is matched by a submitted signal, which is the state the table shows safe.
[vulkan_forward_waits.hh](../../../libs/graphics/shaped-graphics/backends/vulkan/src/shaped-graphics/backends/vulkan/vulkan_forward_waits.hh) explains it.
`create_vulkan_context` and `enumerate_vulkan_adapters` take it around their instance creation.
The barrier applies on every vendor, since no vendor is known before an instance exists, and it costs nothing while no wait is pending.
The test that found it runs again on the iGPU, and passes.

What it does not cover: a process's own `vkCreateInstance` outside sg beside sg's pending waits, and the cross-API cases.
A D3D12 device created beside the pending wait, and an instance created beside a D3D12 queue's wait, were not measured.
Neither was the RX 580 under its older driver.

## Draft upstream report

Not posted.

> **Title:** vkCreateInstance deadlocks while another device has a queued wait-before-signal with work behind it
>
> **System:** AMD Radeon iGPU (RDNA 2), Vulkan driver 2.0.353 (Adrenalin 2026.04.17), Windows 11 (10.0.26300).
>
> **Problem:** device A queues a `vkQueueSubmit` that waits on a timeline semaphore value not yet signalled, with one command buffer.
> Another thread then calls `vkCreateInstance`, which never returns, inside a `D3DKMTEscape` under `amdvlk64.dll`.
> The `vkQueueSubmit` that would signal the value, from a second queue of device A, never returns either, so the process deadlocks and cannot be terminated.
> Without the command buffer, or with the signal submitted before the instance is created, everything finishes in milliseconds.
>
> **Reproduction:** one C++ file, attached; `repro.exe --device <iGPU>` hangs, `--no-work` and `--signal-first` finish.

## Re-check when

AMD ships a Vulkan driver after 2.0.353: run `uv run run.py`, ideally right before a reboot.
Once it exits 0, the barrier around instance creation can go, unless NVIDIA's entry still needs it for its own reasons, which it does not: NVIDIA's deadlock is in device creation alone.

# AMD Vulkan: vkCreateInstance deadlocks against a pending wait-before-signal with work behind it

**Status:** open, reproduced standalone with Vulkan and D3D12 waits, not yet filed upstream, worked around in shaped-graphics; measured on 2026-12-01.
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

## It crosses from D3D12 to Vulkan

[cross-api/repro.cc](cross-api/repro.cc) puts the wait in one API and the creation in the other, on the same adapter, matched by LUID.
The D3D12 wait is `ID3D12CommandQueue::Wait` on a fence, with one `CopyBufferRegion` behind it, released by a second queue's `Signal`.

| wait in | with work | the other thread creates | result |
|---|---|---|---|
| Vulkan | no | a D3D12 device | ok |
| D3D12 | no | a Vulkan instance | ok |
| D3D12 | no | a Vulkan device | ok |
| Vulkan | yes | a D3D12 device | ok |
| D3D12 | yes | a Vulkan device | ok |
| D3D12 | yes, on the Intel Arc B580 | a Vulkan instance | ok |
| **D3D12** | **yes** | **a Vulkan instance** | **HUNG**: no instance, and the D3D12 `Signal` never returns |

So the D3D12 wait counts exactly as a Vulkan one does, and only `vkCreateInstance` is the call that hangs.
D3D12 device creation beside either wait is fine, which matches NVIDIA's entry, where `D3D12CreateDevice` waited for nothing either.
A D3D12 device beside a D3D12 wait cannot be posed in one process, since a D3D12 device is a per-adapter singleton.

## Why it is not our bug

`repro.cc` uses nothing beyond the Vulkan loader, and every step is legal Vulkan.
Two threads each make one driver call, and neither returns.
The same program on Intel's driver, and on this driver with the signal submitted first, finishes in under 250 ms.

## Reproducing it

    uv run run.py [--device N] [--vulkan-sdk <dir>]

It builds `repro.cc` with clang-cl into one stable directory under the temp folder, runs the three controls, then the case.
`--cross` runs the cross-API table above instead, with the D3D12 wait against a Vulkan instance as its case.
`--device` is the physical device in the loader's order; by default the first AMD one reporting Vulkan 1.4 or newer.
On the machine above that is the iGPU under its current driver, rather than the RX 580's older driver, which lists the iGPU a second time.
It exits 1 when the case hangs and every control finishes, and 0 when the case finishes.
**Each run that reproduces leaves one process only a reboot clears**, and `run.py` never waits on it past its deadline.

## What we do about it

**sg keeps its instance creation inside its `device_driver_barrier`, and the barrier counts both backends' waits.**
[context/impl/forward_waits.hh](../../../libs/graphics/shaped-graphics/src/shaped-graphics/context/impl/forward_waits.hh) explains it.
It already kept vulkan's device creation and teardown clear of NVIDIA's deadlock, and moved from the vulkan backend into sg's core for this one.
Each completion timeline, dx12's and vulkan's alike, records the waits queued on it ahead of their signals and the signals once queued.
The barrier holds new such waits back and waits until every queued one is matched, which is the state both tables show safe.
`create_vulkan_context` and `enumerate_vulkan_adapters` take it around their instance creation, on every vendor, since no vendor is known before an instance exists.
It costs nothing while no wait is pending.
Two tests hold it: `sg vulkan - a device create waits for a stream a submitted list is waiting on`, and `sg - a vulkan context created beside a dx12 list waiting on a stream waits for the stream`.
Both hung on the iGPU before the change, and pass on it after.

What it does not cover: a `vkCreateInstance` of a process's own beside sg's pending waits, and sg's waits beside another library's.
The RX 580 under its older driver was not measured.

## Draft upstream report

Not posted.

> **Title:** vkCreateInstance deadlocks while another device has a queued wait-before-signal with work behind it
>
> **System:** AMD Radeon iGPU (RDNA 2), Vulkan driver 2.0.353 (Adrenalin 2026.04.17), Windows 11 (10.0.26300).
>
> **Problem:** device A queues a `vkQueueSubmit` that waits on a timeline semaphore value not yet signalled, with one command buffer.
> A D3D12 queue's `Wait` on an unsignalled fence, with a command list behind it, does the same.
> Another thread then calls `vkCreateInstance`, which never returns, inside a `D3DKMTEscape` under `amdvlk64.dll`.
> The `vkQueueSubmit` that would signal the value, from a second queue of device A, never returns either, so the process deadlocks and cannot be terminated.
> Without the command buffer, or with the signal submitted before the instance is created, everything finishes in milliseconds.
>
> **Reproduction:** one C++ file, attached; `repro.exe --device <iGPU>` hangs, `--no-work` and `--signal-first` finish.

## Re-check when

AMD ships a Vulkan driver after 2.0.353: run `uv run run.py`, ideally right before a reboot.
Once it exits 0, the barrier around instance creation can go, unless NVIDIA's entry still needs it for its own reasons, which it does not: NVIDIA's deadlock is in device creation alone.

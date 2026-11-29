# Intel Vulkan: a pool reset while recording breaks the next recording, once what it referenced is destroyed

**Status:** open, reproduced standalone, not yet filed upstream, worked around in shaped-graphics' Vulkan backend; measured on 2026-11-29.
**Affects:** Intel's Vulkan driver 101.9150 (1663934) on an Arc B580, with and without the validation layers.
**Found by:** `sg vulkan native-spirv backend`, whose ray-tracing assert test saw every ray miss about one run in four.
It showed when 458392ca5 added a test, which moved that test to where the shuffled order put it right after a dropped list.

## What happens

A command buffer records an acceleration-structure build and is never ended.
What that build referenced is destroyed: the structure, its storage and its scratch.
Its pool is then reset, and the same command buffer records an ordinary BLAS build, a TLAS over it and a ray query.

That second recording does not do what it says.
In `repro.cc` the submit loses the device.
In shaped-graphics the same sequence left the second BLAS empty, so every ray missed it, or made a raygen count three launches per thread; the device was lost now and then too.

## The trigger

Each row is `repro.cc`'s mode on the Arc B580, the BLAS, TLAS and query always recorded into the same command buffer of one fresh pool.

| mode | before the real recording | result |
|---|---|---|
| `fresh` | nothing | 64 of 64 rays hit |
| `kept` | a BLAS build recorded, never ended; the pool reset | 64 of 64 rays hit |
| `recording` | the same, and that build's structure, storage and scratch destroyed before the reset | **device lost** |
| `ended` | the same as `recording`, but the command buffer ended before anything is destroyed | 64 of 64 rays hit |

So it takes all three: a recording left open, objects it referenced destroyed, and the pool reset and recorded again.
In shaped-graphics, resetting the pool at once, while everything was still alive, and destroying afterwards still broke it.
Only ending the command buffer first avoids it.

## Why it is not our bug

`repro.cc` is plain Vulkan and the validation layer reports nothing on it.
Destroying an object a recording command buffer references moves that buffer to the invalid state, and `vkResetCommandPool` returns an invalid buffer to the initial state, ready to record.
Nothing in that sequence is invalid usage, and `ended`, which differs only by an end, is fine.

## Reproducing it

    uv run run.py [--sdk <VulkanSDK dir>] [--vendor <hex>]

It compiles `query.comp` with the SDK's `glslangValidator` and `repro.cc` with clang-cl against the SDK's loader; `VULKAN_SDK` names the SDK unless `--sdk` does.
Each mode runs in a process of its own on the first device of the vendor, Intel's unless named.
It exits 1 when `recording` fails and the other three hit every ray, 0 when all four do, and 2 when the run is inconclusive.
On the machine above:

```
fresh      fresh: 64 of 64 rays hit
kept       kept: 64 of 64 rays hit
recording  recording: the device was lost (-4)
ended      ended: 64 of 64 rays hit
REPRODUCED: a command buffer reset while recording, after what it referenced was destroyed, breaks what is recorded into it next
```

## What we do about it

A dropped command list's command buffer is ended before its pool goes back to the free set, a rendering scope it left open closed first.
`reclaim_unsubmitted_command_list` does it, and names this directory:
[vulkan_command_list.cc](../../../libs/graphics/shaped-graphics/backends/vulkan/src/shaped-graphics/backends/vulkan/vulkan_command_list.cc).
`sg vulkan - the list that reuses a dropped list's pool traces the BLAS it builds` puts a trace into a dropped list's pool on every Vulkan device.
The end is valid on every driver and costs one call, so it is not keyed to Intel, and it stays when Intel fixes this.

## What to re-check

On an Intel driver update, run `run.py`; exit 0 retires this entry, and the end stays either way.
The regression test fails without the end on the Arc B580 (`0 == 32`), which is how to tell a fixed driver from the workaround.

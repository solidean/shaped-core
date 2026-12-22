# Intel D3D12: an enhanced barrier after an acceleration-structure copy does not order the copy

**Status:** reproduced standalone, not yet filed with Intel; worked around in shaped-graphics.
**Affects:** Intel's D3D12 driver 32.0.101.9175 on an Arc B580, the newest release as of December 2026, on Windows 11.
The system D3D12 runtime and the Agility SDK 1.621 alike.
**Found by:** sg's "a compacted BLAS built to be refit is refit as its source is" in `refit-test.cc`, which hung the GPU on Intel's dx12 alone and failed the refit tests after it.

## What happens

A triangle BLAS built with `ALLOW_UPDATE | ALLOW_COMPACTION` is copied with `CopyRaytracingAccelerationStructure` in `COMPACT` mode.
An enhanced barrier on the copy then orders it before a TLAS build that reads it, or before an update of the copy in place.
On Intel the TLAS over the copy meets nothing, as if the copy had not been written yet, and the update in place removes the device (`DXGI_ERROR_DEVICE_HUNG`).
A legacy UAV barrier on the copy in the same place makes both right.

## Why it is the driver and not us

The repro uses nothing of ours, and only the kind of barrier after the copy changes:

| mode, barrier after the copy | Intel 32.0.101.9175 | AMD 32.0.21045.29003 | NVIDIA 32.0.16.2147 |
|---|---|---|---|
| the source traced, no copy | right | right | right |
| copy traced, legacy UAV barrier | right | right | right |
| copy updated in place, legacy UAV barrier | right | right | right |
| copy traced, enhanced buffer barrier from `COPY_RAYTRACING_ACCELERATION_STRUCTURE` | **misses** | right | right |
| copy traced, the same as a global barrier | **misses** | right | right |
| copy traced, the buffer barrier from `SYNC_ALL` | **misses** | right | right |
| copy updated in place, enhanced buffer barrier | **device hung** | right | right |
| copy traced, no barrier at all | misses | right | misses |

The enhanced barriers sync from the copy's own scope, or from every scope, with the structure's write access, to a build's read and write.
That is what the enhanced-barrier spec asks for, and the debug layer, GPU-based validation included, reports nothing about them.
The row without a barrier shows the test can see a missing one: NVIDIA's copy misses there too.
On Intel every enhanced barrier gives what no barrier gives.

Measured beside these but not kept in the repro, since none changed a row:

- storage created with `D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE` through `CreateCommittedResource3`;
- a buffer barrier syncing from `BUILD_RAYTRACING_ACCELERATION_STRUCTURE`;
- the Agility SDK 1.621 in place of the system runtime.

## Reproducing it

```raw
uv run run.py --dxc ../../../extern/dxc/.install/bin/dxc.exe
```

`--adapter <part of the name>` picks the GPU, Intel by default.
It runs every row above on the system D3D12 runtime and exits 1 when a legacy barrier orders the copy and an enhanced one does not.

## What we do about it

sg's dx12 `compact_blas` adds a legacy UAV barrier on the copy right after `CopyRaytracingAccelerationStructure` on Intel hardware, beside the enhanced barriers it tracks.
D3D12 allows the two kinds in one command list.

## What to re-check

- Run this against each newer Intel driver; once it exits 0, drop the vendor check in `raytracing_compact_blas` in `dx12_raytracing.cc`.
- Whether the copy in `CLONE` mode, which sg does not record, needs the same: not measured.

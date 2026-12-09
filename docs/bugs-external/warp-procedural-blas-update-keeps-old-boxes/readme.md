# WARP from NuGet: an in-place update of a procedural BLAS keeps its last box and loses its first

**Status:** open, not yet filed upstream.
Its test is skipped on the affected WARP through the known issue `warp-procedural-blas-update-keeps-old-boxes` in shaped-graphics.
**Affects:** `d3d10warp.dll` from the `Microsoft.Direct3D.WARP` NuGet package on x64: 1.0.21 (shaped-core's pin), 1.0.23 (the newest stable) and 1.65535.23-preview (the newest preview); December 2026.
The same on the system D3D12 runtime and on the Agility SDK 1.621.
**Not affected:** the WARP that ships with Windows, 10.0.26100.10248, and the AMD Radeon iGPU's driver 32.0.21045.29003, the run's control.
**Found by:** sg's "a refit of a procedural BLAS moves its boxes, and a ray through where they were misses", failing on the Windows Clang CI job's WARP and never on hardware.

## What happens

A BLAS of one geometry holding n opaque AABBs is built with `PREFER_FAST_TRACE | ALLOW_UPDATE`, then updated in place: `PERFORM_UPDATE`, its source and destination the same structure.
With n = 1 the update is right.
With n ≥ 2 the updated structure is wrong in two ways at once:

- **The last box stays where it was built**, wherever the update moved it.
- **The first box is lost**: no ray reaches it, even when the update hands it the very box it was built with.

The boxes between are updated right.
A fresh build of the moved boxes is right, and so is the structure before the update.
Whether the update shares the build's command list, behind a UAV barrier, or follows it in a submission of its own makes no difference.

## Reproducing

```
uv run run.py
```

It builds `repro.cc` with clang-cl, on the system runtime and again exporting `D3D12SDKVersion` for the Agility runtime,
and runs every mode for one to four boxes on the system WARP, on the NuGet WARP staged beside the exe, and on the first hardware adapter.
`candidates.hlsl` (`candidates.dxil`, compiled by `dxc -T cs_6_5`) traces sixteen rays along +z at x = 0.25, 0.75, …, 7.75,
and each lane stores a bit per primitive that became a procedural candidate, committing none.
Box k spans x from 2k to 2k + 2; the update moves every box by +20 along x, past every ray.

`--warp-dll` and `--agility-bin` default to shaped-core's fetched copies; pass another `d3d10warp.dll` to test another WARP.
It exits 1 when the NuGet WARP's update traces wrong while its built and rebuilt controls trace right, 0 when every run is right.

## The matrix

The masks are a hex digit per ray; `want` is what the structure holds.
Every row reads the same on the system runtime and on Agility 621, and with or without `--separate`.

| boxes | mode | NuGet WARP 1.0.21, 1.0.23 and 1.65535.23-preview | want | system WARP, AMD |
|---|---|---|---|---|
| 1 | update | `0000000000000000` | `0000000000000000` | right |
| 2 | built | `1111222200000000` | `1111222200000000` | right |
| 2 | rebuild | `0000000000000000` | `0000000000000000` | right |
| 2 | update-same | `0000222200000000` | `1111222200000000` | right |
| 2 | update | `0000222200000000` | `0000000000000000` | right |
| 3 | update-same | `0000222244440000` | `1111222244440000` | right |
| 3 | update | `0000000044440000` | `0000000000000000` | right |
| 4 | update-same | `0000222244448888` | `1111222244448888` | right |
| 4 | update | `0000000000008888` | `0000000000000000` | right |

## Why it is the driver and not us

The repro is D3D12 alone, and the same exe is right on the system WARP and on hardware.
`update-same` changes nothing the update reads, so no input of ours can explain it losing box 0.
A triangle BLAS updated the same way is right on the same WARP: sg's triangle refit test passes there.

## What shaped-core does about it

Nothing in sg works around it, since WARP is a test adapter and the update is right everywhere else.
The procedural refit test skips through the known issue on a dx12 software adapter reporting a driver up to 1.0.23; the system WARP reports 10.0 or 6.2 and still runs it.

## Re-checking

After a WARP bump in `extern/warp/dependency.yml`, run `uv run run.py` against the new `d3d10warp.dll`.
If it exits 0, drop the known issue and this entry's skip; if it still reproduces, raise the version the known issue names.

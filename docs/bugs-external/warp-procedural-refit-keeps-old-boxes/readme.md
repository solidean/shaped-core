# WARP 1.0.21: an in-place refit of a procedural BLAS keeps its second box where it was built

**Status:** reproduced standalone, not yet filed upstream.
Its test is skipped on WARP 1.0.21 through sg's known issue `warp-procedural-refit-keeps-old-boxes`.
**Affects:** WARP from the `Microsoft.Direct3D.WARP` NuGet package, `d3d10warp.dll` on x64: 1.0.21, 1.0.23 and 1.65535.23-preview, the newest stable and preview.
Seen on CI's Windows Clang job and a local Windows 11 machine, December 2026.
The WARP that ships with Windows, 10.0.26100.10248, refits it right.
**Found by:** sg's "a refit of a procedural BLAS moves its boxes, and a ray through where they were misses" in `refit-test.cc`, failing on the dx12 WARP and never-block drivers and nowhere else.

## What happens

A BLAS holds one procedural geometry of two boxes, `[0, 2]^3` and `[2, 4] x [0, 2] x [0, 2]`, built with `ALLOW_UPDATE`.
A refit with `PERFORM_UPDATE` moves both 10 along x, past every ray, with the BLAS's own address as both source and destination.
An 8x8 grid of rays along +z through the boxes' old place must then meet nothing.
On WARP 1.0.21 the 16 rays under the second box still hit it, as primitive 1; the first box has moved.

## Why it is the driver and not us

The repro uses nothing of ours, and each variable alone separates the right result from the wrong one:

| WARP | as built | built at the moved boxes | refit into another buffer | refit in place |
|---|---|---|---|---|
| system, 10.0.26100.10248 | right, 16 / 16 | right, 0 / 0 | right, 0 / 0 | right, 0 / 0 |
| NuGet 1.0.21 | right, 16 / 16 | right, 0 / 0 | right, 0 / 0 | **wrong, 0 / 16** |

The same AABB buffer, the same geometry desc and the same flags give the right structure when the update writes a second buffer, and the wrong one when it writes the source.
In sg the refit of a triangle BLAS in place is right on the same WARP, as are the procedural refit on NVIDIA's dx12 and vulkan drivers.
Moving the refit into its own command list after an idle changes nothing, so it is not an ordering of ours.

## How many boxes it takes

A variant of the repro measured one to four boxes, box k spanning x from 2k to 2k + 2, each refit in place:

- **One box refits right.**
- **With two or more, the last box stays where it was built and the first is lost**: no ray reaches box 0 even when the refit hands every box the place it was built at.
- The boxes between refit right.

That held on 1.0.21, 1.0.23 and 1.65535.23-preview alike, on the system D3D12 runtime and on the Agility SDK 1.621, and with the refit in the build's command list or after an idle.
The system WARP and AMD's dx12 driver 32.0.21045.29003 were right in every row.

## Reproducing it

```raw
uv run run.py --warp ../../../extern/warp/.install/bin/d3d10warp.dll --dxc ../../../extern/dxc/.install/bin/dxc.exe
```

`uv run extern/warp/fetch-warp.py` fetches that WARP, and `extern/dxc` the dxc.
It runs every mode on the system's WARP and on the given one, on the D3D12 runtime Windows ships, and exits 1 when only the given WARP's in-place refit is wrong.

## What we do about it

Nothing in sg's refit changes: refitting in place is what DXR allows and what every other driver does right.
The one test skips on dx12 WARP whose driver version starts with `1.0.21.0`, the loaded `d3d10warp.dll`'s own version, through `known_issues.cc`.

## What to re-check

- 1.0.23 and 1.65535.23-preview still show it; 1.0.22 was not tried.
  Run this against each newer WARP, and move `extern/warp`'s pin to the first that is right.
- When the pin moves, the known issue keyed to `1.0.21.0` stops matching, so the test runs again on its own.

# Windows' own WARP faults in a TLAS build holding an instance that names no BLAS

**Status:** reproduced standalone, not yet filed upstream.
Its two tests are skipped on that WARP through sg's known issue `warp-tlas-null-blas-instance-crashes`.
**Affects:** the WARP that ships with Windows, `d3d10warp.dll` 10.0.26100.10248 on x64, which sg reports as driver `6.2.26100.10248` (the DLL's fixed file version).
WARP 1.0.21 from the `Microsoft.Direct3D.WARP` NuGet package, which CI pins, builds and traces it right.
**Found by:** sg's GPU-written TLAS and BLAS-slot tests in `partitioned-tlas-test.cc`, which segfault `shaped-graphics-test --thorough` on a machine that has not fetched `extern/warp`.

## What happens

A TLAS of two instances of one triangle BLAS, the second with an `AccelerationStructure` of 0.
D3D12 defines such an instance as inactive: no ray meets it.
The build faults on WARP's thread pool with an access violation, and the process ends; nothing is traced.

## Why it is the driver and not us

The repro uses nothing of ours, uploads its instance descriptions from the CPU, and differs between its modes only in that one address:

| WARP | both instances valid | second names no BLAS, build only | second names no BLAS, traced |
|---|---|---|---|
| system, 10.0.26100.10248 | right, 32 / 32 | **faults, 5 of 5** | **faults, 5 of 5** |
| NuGet 1.0.21 | right, 32 / 32 | right, 50 of 50 | right, 32 / 0, 50 of 50 |

1.0.21 stays right with four devices of one process building and tracing it at once.
NVIDIA's and AMD's dx12 drivers trace sg's tests with such instances right.

## Reproducing it

```raw
uv run run.py --warp ../../../extern/warp/.install/bin/d3d10warp.dll --dxc ../../../extern/dxc/.install/bin/dxc.exe
```

`uv run extern/warp/fetch-warp.py` fetches that WARP, and `extern/dxc` the dxc; `--warp` may be left out to test the system's alone.
It exits 1 when a WARP faults or traces wrong on the inactive instance while both controls are right.
`repro.exe <shader.dxil> --null --threads N --trials M` runs the trials on N devices at once.

## What we do about it

Nothing in sg changes: an instance naming no BLAS is what DXR allows, and what `accel.no_blas()` and a released `blas_slots` slot write.
The two tests that write one skip on dx12 WARP whose driver version starts with `6.2.26100.10248`, through `known_issues.cc`.
CI runs the pinned 1.0.21, so it still runs both.
A flake on 1.0.21 in the same tests is a separate question, [bug-sg-warp-tlas-build-faults-under-ci](../../../libs/graphics/shaped-graphics/docs/issues/bug-sg-warp-tlas-build-faults-under-ci.md).

## What to re-check

- After a Windows update, run this without `--warp`; the known issue keyed to `6.2.26100.10248` stops matching a newer WARP on its own, so the tests then show whether it is fixed.

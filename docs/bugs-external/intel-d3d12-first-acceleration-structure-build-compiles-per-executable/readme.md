# Intel: the first acceleration-structure build of each new executable name compiles for 18 s while it is recorded

**Status:** open, reproduced standalone, not yet filed upstream, hidden by a warm-up thread in sg's dx12 and vulkan backends; measured on 2026-12-01.
**Affects:** Intel Arc B580, driver 32.0.101.9150, Windows 11, the system D3D12 runtime; vulkan too.
**Found by:** another project's CI, where every ray-tracing test binary paid it once and ran past its timeout; confirmed here with `repro.cc`.

## What happens

The first `BuildRaytracingAccelerationStructure` recorded in a process blocks its calling thread for about 18 s.
It is paid inside the record call, on the CPU, before anything is submitted: `repro.cc` never executes its command list.
Device creation costs nothing extra, and so does the prebuild query.
A second build recorded right after the first costs nothing.

The driver caches the result per executable name.
A second run of the same executable records its first build in 10 ms.
The identical binary copied under a name the driver has not seen pays the full 18 s again.

[intel-agility-process-recompiles-acceleration-structure-kernels](../intel-agility-process-recompiles-acceleration-structure-kernels/readme.md) is the same compile, with the cache off altogether.
A process on the Agility runtime pays it on every run, not only under a new name.
Vulkan pays it the same way: that entry's `repro.exe --vulkan blas` under a new name spent 17.5 s in `vkCmdBuildAccelerationStructuresKHR`, and 0.015 s on its next run.
`repro.cc` checks dx12 only.

## The trigger

Each row is a fresh process running `repro.exe`, one triangle BLAS with `PREFER_FAST_TRACE`, timing the record call alone.

| adapter | process | first build | second build |
|---|---|---|---|
| Intel Arc B580, 32.0.101.9150 | a new executable name | 17.7 s | 0 s |
| Intel Arc B580 | the same name again | 0.010 s | 0 s |
| Intel Arc B580 | the identical binary under another new name | 18.2 s | 0 s |
| AMD Radeon iGPU (RDNA 2), 32.0.21042.62 | a new executable name | 0.55 s | 0 s |
| AMD Radeon iGPU | the identical binary under another new name | 0.001 s | 0 s |

The AMD rows are the control, from `run.py --vendor 1002` on the same machine.
AMD's driver also pays something once, but only half a second, and only once per machine rather than once per name.

So the bug needs exactly two things:

- **An acceleration-structure build recorded on a command list.** Executing the list is not needed, and the geometry does not matter: one triangle costs what a real scene costs.
  The existing entry found the build kind and its flags do not matter either, since a process pays only for its first build of any kind.
- **An executable name the driver's cache has no entry for.** A path or the contents changing do not count; a name does.
  A driver update presumably empties the cache too; that was not measured.

## Why it is not our bug

`repro.cc` is D3D12, DXGI and the C++ standard library, about 140 lines, with no shader and no queue submission.
Its 18 s are spent inside one driver call, and AMD's driver records the same call in under a second.

## Reproducing it

    uv run run.py [--vendor <hex PCI id>]

It builds `repro.cc` with clang-cl into one stable directory under the temp folder.
It then runs copies under two fresh names: the first name twice, the second name once.
`--vendor` runs on the first ray-tracing adapter of one PCI vendor, `1002` for AMD, instead of the high-performance one.
It exits 1 when both new names pay seconds and the repeated one pays milliseconds, and 0 when a new name is fast.
A run takes about 40 s on the affected driver.
Each run leaves two entries in the driver's cache (`%USERPROFILE%\AppData\LocalLow\Intel\ShaderCache`), since every copy has a name never seen before.

On the machine above it prints:

```
a new executable name (repro-1796114086469328400.exe):
    device=0.129 first=17.706 second=0.000  adapter=Intel(R) Arc(TM) B580 Graphics vendor=8086
the same name again:
    device=0.046 first=0.010 second=0.000  adapter=Intel(R) Arc(TM) B580 Graphics vendor=8086
the identical binary under another new name (repro-1796114086472587900.exe):
    device=0.075 first=18.215 second=0.000  adapter=Intel(R) Arc(TM) B580 Graphics vendor=8086
first build: 17.706 s cold, 0.010 s warm, 18.215 s renamed
REPRODUCED: the first acceleration-structure build compiles for seconds once per executable name
```

## What it costs us

- **Every test binary that builds an acceleration structure** pays 18 s on its first run after a build under a new name or a driver update, on an Intel GPU.
  Every later run reads the cache.
- **Applications**, `shaped-view` included, would freeze for 18 s at their first ray-traced frame on first launch, because the thread that records the first build is the render thread.
  The warm-up below shortens that to whatever of the compile is left when the first build comes.
- **CI** pays it on every run of a runner whose cache starts empty, if that runner has an Intel GPU.

## What we do about it

**sg's dx12 and vulkan backends record one throwaway build early, on a thread of their own**, which hides the stall without removing it.
[dx12_builder_warmup.cc](../../../libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_builder_warmup.cc) holds dx12's recording.
[vulkan_builder_warmup.cc](../../../libs/graphics/shaped-graphics/backends/vulkan/src/shaped-graphics/backends/vulkan/vulkan_builder_warmup.cc) holds vulkan's.
The first sign of a hardware trace starts it once per context: a binding layout reaching a tlas, a ray-tracing pipeline, or a buffer meant as a build input.
It records a single-triangle BLAS on a list of its own, never submits it, and releases everything; the context joins it before it shuts down.
`sg::builder_warmup` in either backend's config decides, and `SC_SG_AS_WARMUP=on|off` overrides its `automatic`, which is Intel's vendor id alone.

The driver does not compile twice: a build recorded while the warm-up compiles waits for that compile to finish.
Each row is a fresh process under a new name, the real build recorded 6 s after the warm-up started.

| API | warm-up's build | real build's wait | a cold run without the warm-up, just before |
|---|---|---|---|
| dx12 | 17.0 s | 11.0 s | — |
| vulkan | 27.9 s | 21.9 s | 27.6 s |
| vulkan | 19.0 s | 13.0 s | 18.4 s |

The vulkan compile varies between 18 s and 28 s from one cold process to the next, so its rows pair each warm-up with a cold run beside it.
The measurements used throwaway variants of `repro.cc` and of the Agility entry's, with a second thread recording on its own list or pool.

## Draft upstream report

Not posted; it is here for whoever files it at the [IGCIT tracker](https://github.com/IGCIT/Intel-GPU-Community-Issue-Tracker-IGCIT/issues).

> **Title:** First D3D12 acceleration-structure build of each new executable blocks for ~18 s in the record call
>
> **System:** Arc B580, driver 32.0.101.9150, Windows 11 (10.0.26300).
>
> **Problem:** the first `BuildRaytracingAccelerationStructure` recorded in a process blocks the calling thread for about 18 s, inside the record call.
> The command list does not need to be executed.
> The result is cached per executable name: the next run of the same executable takes 10 ms.
> The identical binary copied under a new name pays the 18 s again.
> A single-triangle BLAS costs the same as a real scene.
>
> **Reproduction:** one C++ file, attached: build one triangle BLAS and time only the record call.
> Run it twice (18 s, then 0.01 s), then copy it under a new name and run that (18 s).
>
> **Impact:** each ray-traced application freezes for 18 s at its first ray-traced frame on first launch, and presumably after each driver update.
> Test suites pay it once per test executable.
>
> **Request:** ship the BVH builder precompiled, compile it asynchronously when the device is created, or share its cache across executables.

## Re-check when

Intel ships a driver after 32.0.101.9150: run `uv run run.py`, and once it exits 0, retire this entry.

# External bugs

Compiler and driver bugs we have hit, each with a **standalone reproduction** and what we concluded from it.

A bug lands here once we have stopped suspecting our own code.
Until then it is a finding about shaped-core and belongs in the library's own docs.

## Why a folder rather than a comment

A workaround in the tree says *what* we do about a bug.
It cannot say whether the bug is still there, whether it is ours, or what it takes to trigger.
Those questions come back every time a toolchain or a driver updates, and re-deriving the answer is the expensive part.

So each entry carries the answer as something runnable.

## When the evidence points outside our code

Driver and compiler bugs are common here, so this is the standing procedure rather than a judgment call each time.
Once the evidence points at a driver, a runtime or a compiler, the work is three steps, in order:

1. **Reduce it to a standalone repro** in this folder, by the rules below.
   An investigation that stops at "probably the driver" is unfinished: the repro is what settles it, and what a vendor report needs.
2. **Work around it or skip it, keyed to what was measured**: the vendor, the driver, the backend.
   A workaround stays as narrow as the evidence, and a test that cannot run skips through a known issue, never by commenting it out.
3. **Link the two** and record what to re-check after an update.

Where the repro will not reduce, the entry still lands with what was ruled out, marked as not reduced, and the issue stays open for it.

## The rules

- **One directory per bug**, kebab-case, named for the symptom rather than for the file that hit it.
- **`repro.cc`** (or the language's equivalent) depends on **nothing of ours**.
  No clean-core, no shaped-graphics, no `dev.py`, no third-party library beyond the one the bug is in.
  A reproduction that includes our headers cannot answer "is it us", which is the only question that matters.
- **`run.py`** drives the whole thing: finds the toolchain, builds, runs, prints a verdict.
  A `uv` shebang with PEP 723 metadata, matching [dev.py](../../dev.py); it must run from its own directory with no environment set up beforehand.
  Exit **1** when the bug reproduces and **0** when it does not, so it can be used as a check.
- **Minimize.** Cut until removing one more thing makes the bug disappear, then keep that thing and say why the bug needs it.
  A repro that is only *mostly* minimal hides the trigger.
- **`readme.md`** carries what happens and **why it is not our bug**, with the matrix that isolates the trigger.
  Then how to reproduce it, what we do about it in the tree, and what to re-check when the vendor ships an update.
- **Isolate the variable.** Two compilers, two optimization levels, two vendors' drivers — whatever separates "the tool is wrong" from "we are wrong".
  That table is usually the most valuable thing in the entry.
- **Link both ways.** The workaround in the tree names this directory; this directory names the workaround.
- **Before filing, update to the vendor's latest driver or compiler release and reproduce there.**
  Vendors ask for it, rightly: NVIDIA bugs 7188530 and 7188512 were both already fixed in newer branches when they were filed.
  An agent preparing a report checks the installed version against the vendor's newest release first, and asks the user to update when it lags.
  The report then names the version it was reproduced on, and the readme records it.
- **A filed bug links where its progress shows**: a `**Filed:**` line under the readme's status, and the same link in the status column below.
  The link is the one the reporter can open, which is not always the one the vendor's emails carry: NVIDIA's are `https://developer.nvidia.com/bugs/<id>`, never `partners.nvidia.com`.
  A channel that returns no link, as AMD's Bug Report Tool does, gets its date and channel instead, here and in [Filed with AMD](#filed-with-amd).
- **A driver bug a test trips over gets an entry in sg's [known_issues.cc](../../libs/graphics/shaped-graphics/src/shaped-graphics/context/known_issues.cc)**, keyed to what was measured.
  The test skips through `nx::skip_known_issue` under `sg::known_issue_affecting`, rather than spelling the condition out.
  `uv run dev.py test --known-issues` runs those tests anyway, and a pass says the entry may retire.
- **A bug a machine can carry gets a probe** in [known_issues.py](../../tools/dev/lib/toolchain/known_issues.py), when a version or a path gives it away without running anything.
  `dev.py doctor` then warns about it, and so does every command that runs our code, before the failure it explains.

## The entries

| bug | component | status |
|---|---|---|
| [msvc-const-ref-through-type-erased-call](msvc-const-ref-through-type-erased-call/readme.md) | MSVC `cl` 19.51 at `/O2` | filed upstream, quarantined in `function_ref-test.cc` |
| [msvc-arm64-unsigned-to-float-comparison-wrong](msvc-arm64-unsigned-to-float-comparison-wrong/readme.md) | MSVC `cl` 19.44 arm64 at `/O2` | reproduced standalone, not filed, fixed in 19.52, which CI's arm64 job builds with |
| [msvc-coroutine-await-in-aggregate-init-crash](msvc-coroutine-await-in-aggregate-init-crash/readme.md) | MSVC `cl` 19.29 to 19.51 | not filed, compiles on the 19.52 preview, held off by the `co-await-in-initializer` lint rule |
| [vulkan-concurrent-device-lifecycle-deadlock](vulkan-concurrent-device-lifecycle-deadlock/readme.md) | NVIDIA Vulkan driver 591.86 | [filed as NVIDIA 7188512](https://developer.nvidia.com/bugs/7188512) with its cross-API form, fixed from R615 per NVIDIA, not reproduced on 621.47, worked around in shaped-graphics |
| [nvidia-raytracing-device-lifecycle-cross-api-deadlock](nvidia-raytracing-device-lifecycle-cross-api-deadlock/readme.md) | NVIDIA driver 591.86 and 610.88, Vulkan and D3D12 | [filed as NVIDIA 7188512](https://developer.nvidia.com/bugs/7188512), fixed from R615 per NVIDIA, not reproduced on 621.47, worked around in shaped-graphics |
| [nvidia-device-create-vs-pending-wait-deadlock](nvidia-device-create-vs-pending-wait-deadlock/readme.md) | NVIDIA Vulkan driver, RTX 5070 Ti | [filed as NVIDIA 7188530](https://developer.nvidia.com/bugs/7188530), fixed from R610 per NVIDIA, not reproduced on 621.47, worked around in shaped-graphics |
| [nvidia-reorder-payload-qualifiers-across-pipelines](nvidia-reorder-payload-qualifiers-across-pipelines/readme.md) | NVIDIA D3D12 driver 621.01, RTX 5070 Ti, Agility SDK 1.620.1 | reproduced standalone, [filed as NVIDIA 7188552](https://developer.nvidia.com/bugs/7188552), worked around in SGL's DXIL writer |
| [nvidia-mesh-groupshared-atomics-lost](nvidia-mesh-groupshared-atomics-lost/readme.md) | NVIDIA D3D12 driver 621.01, RTX 5070 Ti | reproduced standalone, [filed as NVIDIA 7188447](https://developer.nvidia.com/bugs/7188447), its one test skipped on NVIDIA in shaped-rendering |
| [nvidia-vulkan-vec3-struct-array-composite-misplaced](nvidia-vulkan-vec3-struct-array-composite-misplaced/readme.md) | NVIDIA vulkan driver 617.14 and 621.47, RTX 5070 Ti and RTX 5070 laptop GPU | reproduced standalone, not yet filed, worked around in SGL's SPIR-V (EMIT-307) where sg reports `float3_table_workaround` |
| [nvidia-d3d12-ray-query-loop-value-lost](nvidia-d3d12-ray-query-loop-value-lost/readme.md) | NVIDIA D3D12 driver 610.88, RTX 5080 | reproduced standalone, [filed as NVIDIA 6880091](https://developer.nvidia.com/bugs/6880091), fixed in R620 per NVIDIA, not reproduced on 621.47; worked around in SGL's dx12 emit (EMIT-295), until a fixed driver |
| [nvidia-d3d12-inlined-function-debug-info-without-linkage-name-ends-process](nvidia-d3d12-inlined-function-debug-info-without-linkage-name-ends-process/readme.md) | NVIDIA D3D12 driver 621.47, RTX 5080, the debug layer on | reproduced standalone, not yet filed, worked around in SGL's DXIL writer |
| [nvidia-ngx-init-fails-until-d3d12createdevice-ran](nvidia-ngx-init-fails-until-d3d12createdevice-ran/readme.md) | NGX of DLSS SDK 310.9.1, NVIDIA drivers 610.88 and 621.47, RTX 5080, Agility SDK 1.620.1 | fixed by Agility SDK 1.621.0: DLSS reported unavailable in a process on the 1.620.1 runtime alone |
| [d3d12-cached-pso-static-sampler-mixup](d3d12-cached-pso-static-sampler-mixup/readme.md) | NVIDIA D3D12 driver 32.0.15.9186, RTX 5070 Ti | [filed as NVIDIA 7188459](https://developer.nvidia.com/bugs/7188459), worked around in shaped-graphics |
| [intel-d3d12-cached-pso-draws-nothing](intel-d3d12-cached-pso-draws-nothing/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580 | not yet filed, its tests skipped in shaped-viewer |
| [intel-d3d12-view-instancing-draws-nothing](intel-d3d12-view-instancing-draws-nothing/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580 | not yet filed, worked around in the shaders that draw by view |
| [intel-d3d12-view-instanced-cached-blob-crashes](intel-d3d12-view-instanced-cached-blob-crashes/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580 | reproduced standalone, not yet filed, worked around in shaped-graphics |
| [intel-d3d12-strict-reciprocal-product-folds-to-one](intel-d3d12-strict-reciprocal-product-folds-to-one/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580 | not yet filed, its one check skipped in shaped-graphics |
| [intel-float-half-round-trip-folds-away](intel-float-half-round-trip-folds-away/readme.md) | Intel D3D12 and vulkan driver 32.0.101.9150, Arc B580 | not yet filed, logged through `half_math.sgl`'s `known` lines |
| [intel-d3d12-float-blend-sum-varies-between-draws](intel-d3d12-float-blend-sum-varies-between-draws/readme.md) | Intel D3D12 driver 32.0.101.9175, Arc B580 | reproduced standalone, not yet filed, allowed in two of Quest3D's twin tests |
| [nonuniform-indexed-atomics-count-other-lanes](nonuniform-indexed-atomics-count-other-lanes/readme.md) | Intel driver 32.0.101.9150, Arc B580, and AMD driver 32.0.21042.62, Radeon iGPU (RDNA 2), D3D12 and vulkan | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), not yet with Intel, worked around in SGL where sg reports `nonuniform_atomic_workaround` |
| [intel-d3d12-enhanced-barrier-after-acceleration-structure-copy-ignored](intel-d3d12-enhanced-barrier-after-acceleration-structure-copy-ignored/readme.md) | Intel D3D12 driver 32.0.101.9175, Arc B580 | reproduced standalone, not yet filed, worked around in shaped-graphics |
| [intel-d3d12-hit-object-pipeline-removes-device](intel-d3d12-hit-object-pipeline-removes-device/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580, Agility SDK 1.620.1 | not yet filed, its one test skipped in shaped-graphics |
| [intel-agility-process-recompiles-acceleration-structure-kernels](intel-agility-process-recompiles-acceleration-structure-kernels/readme.md) | Intel driver 32.0.101.9150, Arc B580, Agility SDK 1.620.1, dx12 and vulkan | reproduced standalone, not yet filed, test processes on Intel keep to the system runtime |
| [intel-d3d12-first-acceleration-structure-build-compiles-per-executable](intel-d3d12-first-acceleration-structure-build-compiles-per-executable/readme.md) | Intel D3D12 and vulkan driver 32.0.101.9150, Arc B580 | reproduced standalone, not yet filed, hidden by a warm-up thread in sg's dx12 and vulkan backends |
| [amd-d3d12-branching-nonuniform-loads-after-ray-query-hang](amd-d3d12-branching-nonuniform-loads-after-ray-query-hang/readme.md) | AMD D3D12 driver 32.0.32029.2010, RX 9070 XT | reproduced standalone and minimized, not yet filed; worked around in SGL's DXIL writer on AMD, under `ray_query_load_workaround` |
| [amd-d3d12-dxil-without-llvm-ident-crashes](amd-d3d12-dxil-without-llvm-ident-crashes/readme.md) | AMD D3D12 driver 32.0.21042.62, Radeon iGPU (RDNA 2) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), worked around in SGL's DXIL writer |
| [amd-d3d12-inline-ray-query-crashes-compiler](amd-d3d12-inline-ray-query-crashes-compiler/readme.md) | AMD D3D12 driver 32.0.21042.62, Radeon iGPU (RDNA 2) | reproduced standalone; not reproduced from a reset cache on 32.0.21045.29003, so not filed; worked around by signing SGL's DXIL |
| [amd-d3d12-negated-equality-branch-substitutes-constant](amd-d3d12-negated-equality-branch-substitutes-constant/readme.md) | AMD D3D12 driver 32.0.21042.62, Radeon iGPU (RDNA 2) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), worked around in SGL's DXIL writer |
| [amd-d3d12-ray-query-in-vertex-shader-hangs](amd-d3d12-ray-query-in-vertex-shader-hangs/readme.md) | AMD D3D12 drivers 32.0.32029.2010 and 32.0.21042.62, RX 9070 XT and an RDNA 2 iGPU | reproduced standalone and minimized, past 32 vertices in flight, not yet filed; not worked around: a caller traces in a compute shader instead |
| [amd-d3d12-raygen-negated-loop-bool-reads-true](amd-d3d12-raygen-negated-loop-bool-reads-true/readme.md) | AMD D3D12 driver 26.11.2 (32.0.32029.2010), Radeon RX 9070 XT (RDNA 4) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), worked around in SGL's DXIL writer (EMIT-303) |
| [amd-d3d12-raygen-resumes-inactive-lanes-after-traceray](amd-d3d12-raygen-resumes-inactive-lanes-after-traceray/readme.md) | AMD D3D12 driver 32.0.32029.2010 (RDNA 3) and 32.0.31041.1004 (RDNA 4) | reduced standalone by the engine's team (12 or more shader exports trigger it), not reproduced on the RDNA 2 iGPU, filed with AMD on 2026-12-04 (Bug Report Tool, no link), not met in shaped-core |
| [dxc-pixel-signature-packs-primitive-into-vertex-row](dxc-pixel-signature-packs-primitive-into-vertex-row/readme.md) | DXC 1.9.2602, drawn wrong by AMD D3D12 driver 32.0.21042.62, Radeon iGPU (RDNA 2) | reproduced standalone, not yet filed, worked around in SGL's DXIL, DXC's route a known issue on AMD |
| [dxc-loop-sum-closed-form-emits-i33](dxc-loop-sum-closed-form-emits-i33/readme.md) | DXC 1.9.2602 to 1.10.2611; 1.9.2602's output crashes the pinned WARP 1.0.21 | reproduced standalone for DXC, [known as DXC #5059](https://github.com/microsoft/DirectXShaderCompiler/issues/5059) and commented on, worked around in SGL's HLSL for dx12 (EMIT-302) |
| [intel-d3d12-mesh-table-without-root-parameters-hangs](intel-d3d12-mesh-table-without-root-parameters-hangs/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580 | reproduced standalone, not yet filed, worked around in sg's dx12 root signatures |
| [d3d12-mesh-pipeline-without-topology-refuses-its-blob](d3d12-mesh-pipeline-without-topology-refuses-its-blob/readme.md) | the D3D12 runtime, WARP, Intel and AMD alike | reproduced standalone, not yet filed, worked around in sg's dx12 mesh pipelines |
| [d3d12-debug-layer-measures-compacted-refit-as-build](d3d12-debug-layer-measures-compacted-refit-as-build/readme.md) | Windows' own D3D12 debug layer 10.0.26100.10068, on every adapter; the Agility SDK's are right | reproduced standalone, fixed in the Agility SDK, worked around in sg's dx12 refit on the system runtime; a test says when Windows has the fix |
| [intel-vulkan-mixed-empty-hit-groups-crash-compiler](intel-vulkan-mixed-empty-hit-groups-crash-compiler/readme.md) | Intel Vulkan driver 1663934, Arc B580 | not reduced, not filed, worked around in sg's vulkan ray-tracing pipelines |
| [intel-d3d12-mesh-pipeline-built-after-a-restore-draws-nothing](intel-d3d12-mesh-pipeline-built-after-a-restore-draws-nothing/readme.md) | Intel D3D12 driver 32.0.101.9150, Arc B580 | reproduced standalone, not yet filed, worked around in sg's dx12 mesh pipelines |
| [amd-d3d12-ray-query-against-null-structure-hangs](amd-d3d12-ray-query-against-null-structure-hangs/readme.md) | AMD D3D12 drivers 32.0.32029.2010, RX 9070 XT (RDNA 4), and 32.0.21042.62, Radeon iGPU (RDNA 2) | reproduced standalone, not yet filed, not worked around in shaped-core |
| [amd-d3d12-agility-descriptor-heap-read-4gib-high](amd-d3d12-agility-descriptor-heap-read-4gib-high/readme.md) | AMD D3D12 driver 32.0.21042.62, Radeon iGPU (RDNA 2), Agility SDK 1.620, with Vulkan in the process | not reduced, not filed, worked around by keeping that driver on the system runtime |
| [amd-vulkan-cutout-trace-after-another-hangs](amd-vulkan-cutout-trace-after-another-hangs/readme.md) | AMD Vulkan driver 2.0.353, RDNA 2 iGPU, older compiler | reproduced standalone, filed with AMD on 2026-12-04 (Bug Report Tool, no link), worked around in shaped-viewer's cutout reader; a leftover difference skipped by a known issue |
| [amd-vulkan-maximal-reconvergence-atomic-loops-crash-compiler](amd-vulkan-maximal-reconvergence-atomic-loops-crash-compiler/readme.md) | AMD Vulkan driver 2026.04.17 and 26.11.2, LLPC, Radeon RX 9070 XT (RDNA 4) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), its two tests skipped in shaped-graphics |
| [amd-vulkan-instance-create-hangs-beside-pending-wait](amd-vulkan-instance-create-hangs-beside-pending-wait/readme.md) | AMD vulkan driver 2.0.353, Radeon iGPU (RDNA 2) | reproduced standalone, not yet filed, worked around in sg's vulkan device barrier |
| [amd-dxil-flat-local-array-crashes-compiler](amd-dxil-flat-local-array-crashes-compiler/readme.md) | AMD D3D12 compiler 8.18.10.0514, RDNA 3 and RDNA 4, RX 9060 XT and RGA 2.15 | reproduced standalone, not yet filed, worked around in SGL's DXIL writer |
| [amd-vulkan-shared-64-bit-atomic-store-keeps-high-word](amd-vulkan-shared-64-bit-atomic-store-keeps-high-word/readme.md) | AMD vulkan driver 2.0.353, Radeon iGPU (RDNA 2) | reproduced standalone, filed with AMD on 2026-12-04 (Bug Report Tool, no link), worked around in SGL |
| [amd-vulkan-nonuniform-array-length-reads-first-lane](amd-vulkan-nonuniform-array-length-reads-first-lane/readme.md) | AMD vulkan driver 2.0.353, Radeon iGPU (RDNA 2) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), worked around in SGL |
| [amd-vulkan-any-hit-untouched-small-payload-ignores-hit](amd-vulkan-any-hit-untouched-small-payload-ignores-hit/readme.md) | AMD vulkan driver 26.11.2, LLPC, Radeon RX 9070 XT (RDNA 4) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), worked around in SGL's SPIR-V writer (EMIT-304) |
| [amd-vulkan-variable-count-layout-size-omits-binding](amd-vulkan-variable-count-layout-size-omits-binding/readme.md) | AMD vulkan driver 2.0.353, Radeon iGPU (RDNA 2) | reproduced standalone, filed with AMD on 2026-12-03 (Bug Report Tool, no link), worked around in shaped-graphics |
| [radv-aco-scheduler-wrong-bc7-indices](radv-aco-scheduler-wrong-bc7-indices/readme.md) | RADV, Mesa 26.2.0-devel, NAVI33 (RDNA 3) | root cause found, minimized, not yet filed, its tests skipped on that driver |
| [dxc-const-row-major-local-stored-transposed](dxc-const-row-major-local-stored-transposed/readme.md) | DXC 1.9.2602.17 and 1.9.2609.5, every shader model and optimization level | reproduced standalone, not yet filed, worked around in SGL's HLSL text (EMIT-308) |
| [dxc-mesh-output-counts-duplicated-past-branch](dxc-mesh-output-counts-duplicated-past-branch/readme.md) | DXC 1.9.2602.24 to 1.10.2611.19, `ms_6_6` and above | reproduced standalone, [known as DXC #8104](https://github.com/microsoft/DirectXShaderCompiler/issues/8104) and commented on, fixed by PR #8438 in review, a test shader written around it in shaped-graphics |
| [dxc-short-circuit-over-cbuffer-struct-copy-crashes](dxc-short-circuit-over-cbuffer-struct-copy-crashes/readme.md) | DXC 1.8.2502.11 to 1.10.2611.19, `ps_6_6` and above | reproduced standalone, [filed as DXC #9189](https://github.com/microsoft/DirectXShaderCompiler/issues/9189), written around in SGL's HLSL text (EMIT-297) |
| [vulkan-syncval-wait-before-signal-false-race](vulkan-syncval-wait-before-signal-false-race/readme.md) | Khronos validation layer, SDK 1.4.304–1.4.341 | fixed upstream in 1.4.350, flagged by `dev.py doctor` |
| [webgpu-timestamp-write-index-sentinel](webgpu-timestamp-write-index-sentinel/readme.md) | emdawnwebgpu + Dawn, against wgpu | not yet filed, worked around in shaped-graphics |
| [deno-code-cache-stale-same-length-source](deno-code-cache-stale-same-length-source/readme.md) | Deno 2.9.6 | gone in 2.9.7, worked around in dev.py below it |
| [deno-wgpu-sample-mask-crash](deno-wgpu-sample-mask-crash/readme.md) | Deno 2.9.7's wgpu on vulkan, Intel Arc B580 | not filed, not worked around |
| [warp-arm64-pac-fastfail](warp-arm64-pac-fastfail/readme.md) | WARP on Windows 11 arm64 | trigger not yet isolated, worked around in shaped-graphics |
| [warp-raytracing-wrong-capture](warp-raytracing-wrong-capture/readme.md) | system WARP 10.0.26100.9711, x64 | gone in NuGet WARP 1.0.21, its test skipped on WARP in shaped-viewer |
| [warp-tlas-null-blas-instance-crashes](warp-tlas-null-blas-instance-crashes/readme.md) | system WARP 10.0.26100.10248, x64; NuGet WARP 1.0.21 is right | reproduced standalone, not yet filed, its two tests skipped on that WARP in shaped-graphics |
| [warp-procedural-refit-keeps-old-boxes](warp-procedural-refit-keeps-old-boxes/readme.md) | NuGet WARP 1.0.21 to 1.0.23 and 1.65535.23-preview, x64 | reproduced standalone, not yet filed, its one test skipped in shaped-graphics |
| [libcxx-float-h-guard-vs-macos27-math-h](libcxx-float-h-guard-vs-macos27-math-h/readme.md) | Homebrew LLVM 22 libc++, macOS 27 SDK | fixed upstream in LLVM 23, worked around in the build |

## Retiring one

When a vendor ships a fix, `run.py` is what says so.
If it reports the bug gone on every configuration we care about, drop the workaround in the tree, its `known_issues.cc` entry and this directory with it, in the same change.
An entry nobody can retire because nobody knows what "fixed" looks like is the failure this format exists to prevent.

## Filed with AMD

AMD's Bug Report Tool, from Adrenalin, returns no ticket number and no link, so this log is the record of what AMD has.
Each report attaches a standalone package: the entry's `repro.cc`, a `repro.bat` that builds it with `cl`, and pre-built shaders, without Python or anything of ours.
A reply comes by email to the reporter, if at all.

| date | channel | entry | driver re-tested on |
|---|---|---|---|
| 2026-12-03 | Bug Report Tool 1.7 | [amd-d3d12-dxil-without-llvm-ident-crashes](amd-d3d12-dxil-without-llvm-ident-crashes/readme.md) | 32.0.21045.29003 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2) |
| 2026-12-03 | Bug Report Tool 1.7 | [amd-d3d12-negated-equality-branch-substitutes-constant](amd-d3d12-negated-equality-branch-substitutes-constant/readme.md) | 32.0.21045.29003 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2) |
| 2026-12-03 | Bug Report Tool 1.7 | [amd-vulkan-nonuniform-array-length-reads-first-lane](amd-vulkan-nonuniform-array-length-reads-first-lane/readme.md) | vulkan 2.0.353 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2) |
| 2026-12-03 | Bug Report Tool 1.7 | [amd-vulkan-variable-count-layout-size-omits-binding](amd-vulkan-variable-count-layout-size-omits-binding/readme.md) | vulkan 2.0.353 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2) |
| 2026-12-03 | Bug Report Tool 1.7 | [nonuniform-indexed-atomics-count-other-lanes](nonuniform-indexed-atomics-count-other-lanes/readme.md) | D3D12 32.0.21045.29003 and vulkan 2.0.353 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2) |
| 2026-12-03 | Bug Report Tool 1.7 | [amd-d3d12-raygen-negated-loop-bool-reads-true](amd-d3d12-raygen-negated-loop-bool-reads-true/readme.md) | D3D12 26.11.2 (32.0.32029.2010), Radeon RX 9070 XT (RDNA 4), packaged and checked as a control on the RDNA 2 iGPU |
| 2026-12-03 | Bug Report Tool 1.7 | [amd-vulkan-any-hit-untouched-small-payload-ignores-hit](amd-vulkan-any-hit-untouched-small-payload-ignores-hit/readme.md) | vulkan 26.11.2 (LLPC), Radeon RX 9070 XT (RDNA 4), packaged and checked as a control on the RDNA 2 iGPU |
| 2026-12-03 | Bug Report Tool 1.7 | [amd-vulkan-maximal-reconvergence-atomic-loops-crash-compiler](amd-vulkan-maximal-reconvergence-atomic-loops-crash-compiler/readme.md) | vulkan 26.11.2 (LLPC), Radeon RX 9070 XT (RDNA 4), packaged and checked as a control on the RDNA 2 iGPU |
| 2026-12-04 | Bug Report Tool 1.7 | [amd-vulkan-cutout-trace-after-another-hangs](amd-vulkan-cutout-trace-after-another-hangs/readme.md) | vulkan 2.0.353 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2), its modules stripped of debug names |
| 2026-12-04 | Bug Report Tool 1.7 | [amd-vulkan-shared-64-bit-atomic-store-keeps-high-word](amd-vulkan-shared-64-bit-atomic-store-keeps-high-word/readme.md) | vulkan 2.0.353 (Adrenalin 26.11.2), Radeon iGPU (RDNA 2), wrong in 12 of 25 runs |
| 2026-12-04 | Bug Report Tool 1.7 | [amd-d3d12-raygen-resumes-inactive-lanes-after-traceray](amd-d3d12-raygen-resumes-inactive-lanes-after-traceray/readme.md) | D3D12 32.0.32029.2010 (Adrenalin 26.11.2), Radeon RX 7900 XTX (RDNA 3), the engine team's package, sent from our machine with the RDNA 2 iGPU as a control |

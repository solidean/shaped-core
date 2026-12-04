# NVIDIA: an inlined function's debug info without a linkageName ends the process under the debug layer

**Status:** open, reproduced standalone, not yet filed, worked around in SGL's DXIL writer; measured on 2026-12-04.
**Affects:** NVIDIA D3D12 driver 621.47 (32.0.16.2147), GeForce RTX 5080, Windows 11; the system runtime and the Agility SDK 1.619.6 alike, DXC 1.8.2502.11.
Seen first in Lumion (Quest3D's bug B26-M6DL1) on an RTX 4070 Ti with 621.47 and an RTX 4060 Laptop GPU with 621.24, where driver 610.88 compiled the same DXIL.
610.88 is not measured with `run.py`.
**Found by:** Lumion's cold shader prewarm with `shader_debug_info = true`: SGL's DXIL with debug info ended the process creating its first ray-tracing collection.

## What happens

`CreateStateObject` on a ray-tracing pipeline whose DXIL library carries debug info (the `ILDB` part) prints

    fatal   : Internal error: reference to deleted symbol

and ends the process with exit code 1, or with a fail-fast `0xC0000409` inside `nvgpucomp64.dll`.
It never returns an error.
It needs the D3D12 debug layer on; GPU-based validation is not needed.
Without the debug layer the driver does not read `ILDB`, and the same container compiles.

The trigger is one operand of the debug info.
A function inlined into the entry point keeps a `DISubprogram` as the scope of its inlined locations.
When that subprogram has `isDefinition: true` and no `linkageName`, the driver fails.

## The trigger

`shader.hlsl` is a raygen calling one helper, `scale`, which DXC inlines.
DXC's debug module gives `scale` its mangled name as the linkageName.
The variant clears that one operand in the `ILDB` part's bitcode and nothing else:

```diff
-!4 = !DISubprogram(name: "scale", linkageName: "\01?scale@@YAMM@Z", scope: !1, file: !1, line: 3, type: !5, isLocal: false, isDefinition: true, scopeLine: 4, flags: DIFlagPrototyped, isOptimized: false)
+!4 = !DISubprogram(name: "scale", scope: !1, file: !1, line: 3, type: !5, isLocal: false, isDefinition: true, scopeLine: 4, flags: DIFlagPrototyped, isOptimized: false)
```

The locations that point at it are unchanged, `inlinedAt` the raygen's call site:

```llvm
%5 = fmul fast float %4, 3.000000e+00, !dbg !53
!8  = !DISubprogram(name: "raygen", linkageName: "\01?raygen@@YAXXZ", ..., isDefinition: true, ..., function: void ()* @"\01?raygen@@YAXXZ")
!52 = distinct !DILocation(line: 12, column: 17, scope: !8)
!53 = !DILocation(line: 5, column: 14, scope: !4, inlinedAt: !52)
```

Each row is a fresh process under an executable name the driver's shader cache has never seen.

| container | no debug layer | debug layer |
|---|---|---|
| DXC's library, as it wrote it | compiled | compiled |
| its debug module rewritten, nothing changed | compiled | compiled |
| the inlined `scale`'s linkageName cleared | compiled | **ended: "reference to deleted symbol"** |
| ... and its `isDefinition` cleared too | compiled | compiled |
| the entry point's linkageName cleared instead | compiled | compiled |
| the inlined linkageName cleared, as a compute pipeline | compiled | compiled |

So the bug needs all four:

- debug info the driver reads, which takes the debug layer;
- a ray-tracing pipeline, since a compute pipeline from the same edit compiles;
- an inlined function's subprogram that is a definition;
- with no linkageName.

The entry point's own subprogram may lack a linkageName: it carries `function:`, and DXC writes none for a compute shader's entry either.

Lumion's case fits the same rows.
SGL's DXIL writer gave no subprogram a linkageName.
Every SGL ray-tracing library inlines functions, so all 141 of Lumion's failed one after another, not only the first one reported.
In its smallest failing library, a callable of 151,908 bytes, one inlined location was enough, and flattening every location onto the entry's scope made it compile.
Giving every subprogram a linkageName in place, even the same string on all of them and one that names no symbol, made all 141 compile.
So the name is not looked up, only its absence matters.

## Why it is not our bug

The variant is DXC's own module with one optional operand cleared.
Nothing of ours touches it.
LLVM's `DISubprogram` leaves `linkageName` optional: clang omits it for every C function, and LLVM's verifier asks for none.
DXC's own output omits it for an entry point, and this driver compiles that.
The same variant compiles without the debug layer, as a compute pipeline, and, for Lumion's DXIL, on driver 610.88.
A debug-info operand that only names a symbol ending the process in the compiler is the driver's to fix.

## Reproducing it

    uv run run.py [--dxc <dxc.exe>] [--vendor <hex PCI id>] [--verbose]

It builds `repro.cc` with clang-cl and compiles `shader.hlsl` and `compute.hlsl` with the newest Windows SDK's dxc, `-Zi -Qembed_debug`, unless `--dxc` names one.
It rewrites each container's `ILDB` part record by record, unabbreviated, with the one operand changed.
It re-signs each container with the container digest, which the debug layer checks.
Each container becomes a pipeline in a process of its own, with and without the debug layer, on the first NVIDIA adapter unless `--vendor` names another.
The debug layer is Windows' Graphics Tools optional feature.
It exits 1 when only the cleared inlined linkageName under the debug layer fails, 0 when every arm compiles, and 2 when the run is inconclusive.
On the machine above:

```
DXC's library, as it wrote it  no debug layer  compiled                 adapter: NVIDIA GeForce RTX 5080
DXC's library, as it wrote it  debug layer     compiled                 adapter: NVIDIA GeForce RTX 5080
its debug module rewritten     no debug layer  compiled                 adapter: NVIDIA GeForce RTX 5080
its debug module rewritten     debug layer     compiled                 adapter: NVIDIA GeForce RTX 5080
inlined linkageName cleared    no debug layer  compiled                 adapter: NVIDIA GeForce RTX 5080
inlined linkageName cleared    debug layer     crashed (exit 0x1)       adapter: NVIDIA GeForce RTX 5080
    | creating the ray-tracing pipeline from 6956 bytes, debug layer on
    | fatal   : Internal error: reference to deleted symbol
... and isDefinition cleared   no debug layer  compiled                 adapter: NVIDIA GeForce RTX 5080
... and isDefinition cleared   debug layer     compiled                 adapter: NVIDIA GeForce RTX 5080
entry's linkageName cleared    no debug layer  compiled                 adapter: NVIDIA GeForce RTX 5080
entry's linkageName cleared    debug layer     compiled                 adapter: NVIDIA GeForce RTX 5080
compute, inlined cleared       no debug layer  compiled                 adapter: NVIDIA GeForce RTX 5080
compute, inlined cleared       debug layer     compiled                 adapter: NVIDIA GeForce RTX 5080
REPRODUCED: with the debug layer on, the driver fails a module whose inlined function's DISubprogram has no linkageName
```

`repro.cc` built with `/DAGILITY_SDK_VERSION=619` runs on an Agility SDK runtime in a `D3D12` folder beside it, with the same result.

## What we do about it

SGL's DXIL writer writes each subprogram's own name as its linkageName, the entry point's and the inlined functions' alike.
[writer_lines.cc](../../../libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/dxil/impl/writer_lines.cc) does it in `subprogram`, which names this directory.
It changes only the debug module, so the DXIL that runs stays byte for byte the same.
In [sgl-native-line-table-test.cc](../../../libs/graphics/shaped-shader-library/tests/sgl-native-line-table-test.cc), `scope_problems` refuses a `DISubprogram` without a linkageName.
So the sweep over every entry point SGL's DXIL lowers holds it, and `slib - SGL's DXIL names each subprogram's linkage by its name, an inlined function's and the raygen's alike` checks the names.

## What to re-check

On a driver update, run `run.py` on an NVIDIA GPU.
Exit 0 retires this entry; a linkageName SGL writes costs a string per function and can stay either way.

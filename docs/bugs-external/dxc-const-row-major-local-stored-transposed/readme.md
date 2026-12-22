# DXC: a `const row_major` local, initialized from literals, is stored transposed

**Status:** open, reproduced standalone, not yet filed; SGL's HLSL writes around it (EMIT-308).
**Affects:** every DXC tried: 1.9.2609.5 (01b62ad47, shaped-core's fetched dxc), the Vulkan SDK 1.4.363.1's build of the same commit, and the Windows SDK 10.0.28000.0's 1.9.2602.17.
v1.10.2611 has not been tried.
**Found by:** shaped-graphics' test of a TLAS built from GPU-written instances.
A DXC-compiled shader placed its instance nowhere on dx12, while SGL's own DXIL and both vulkan routes placed it right.

## What happens

A `float3x4` local declared `const row_major` and initialized from literal rows is stored into a `row_major float3x4` field of a structured buffer.
DXC stores the matrix's columns, one after another, where its rows belong:

```
rows written:  (1 0 0 4) (0 1 0 0) (0 0 1 2)
rows stored:   (1 0 0 0) (1 0 0 0) (1 4 0 2)
```

The stored twelve floats are the column-major flattening of the matrix, read back as rows.

## Why it is not our bug

`shader.hlsl` is a plain HLSL compute shader with one local and one store, no include, and nothing of ours.
The same shader with the local's `const` dropped, its order dropped, or its order `column_major` stores the rows, and HLSL gives those four declarations one meaning.
`run.py` compiles it once per row, each changing one ingredient, and reads the constant floats each `bufferStore` or `rawBufferStore` writes from the DXIL text:

| row | every DXC tried |
|---|---|
| as written: `const row_major`, `cs_6_8`, `-O3` | stores the columns |
| `cs_6_0` | stores the columns |
| `-Od` | stores the columns |
| `row_major`, not `const` | stores the rows |
| `const`, no order | stores the rows |
| `const column_major` | stores the rows |
| `static const row_major` | stores the columns |
| initialized from a buffer's values | not folded to constants, so nothing to compare |

So the trigger is a `const` local of `row_major` order with a constant initializer, at every optimization level and shader model.
The buffer field's own `row_major` is not the trigger: the stores are right wherever the local is not both.
Whether a non-constant initializer is affected is not settled here, since its stores name values rather than constants.
Both vulkan routes of the shaped-graphics test passed, DXC's SPIR-V among them, so the SPIR-V backend was not seen to be affected.

## Reproducing it

    uv run run.py

It finds `$DXC` (one path, or several separated by the path separator), shaped-core's fetched dxc, the newest Windows SDK's and the one on `PATH`, and prints the table for each.
It exits 1 when any of them stores the shader as written wrong, 0 when none does, and 2 when it finds no dxc.

## What we do about it in the tree

SGL's HLSL declares a local `affine3`, which it writes as `row_major float3x4` (EMIT-43), without `const`.
That is EMIT-308 in [emitting.md](../../../libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md).
`write_local` of [hlsl.cc](../../../libs/graphics/shaped-graphics-language/src/shaped-graphics-language/emit/impl/hlsl.cc) decides it.
[partitioned-tlas-test.cc](../../../libs/graphics/shaped-graphics/tests/pipeline/partitioned-tlas-test.cc)'s test of GPU-written TLAS instances stores such a local on every backend and traces it:
`sg - a tlas takes instances a compute pass wrote after the host's, held or borrowed alike`.

HLSL written by hand still meets it, since nothing rewrites a shader's text but SGL's writer.
SGL's own DXIL never goes through DXC and is not affected.

## What to re-check after a DXC update

Run `uv run run.py`.
Once it exits 0, EMIT-308 is no longer needed, and the local may keep its `const`.

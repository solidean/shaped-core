# DXC: a loop summing its counter is written as a closed form in i33, which WARP crashes on

**Status:** open, known upstream since 2023; SGL's HLSL for dx12 writes around it (EMIT-302).
**Filed:** as a comment on DXC issue 5059, <https://github.com/microsoft/DirectXShaderCompiler/issues/5059#issuecomment-7408627517>, on 2026-12-04, from the draft below; public.
Issue 5059 is this bug, with the same IR; the comment adds that v1.10.2611 still writes the i33, that 1.9.2609's validator now refuses it, and the WARP crash.
**Affects:** every DXC tried writes the i33, the newest release v1.9.2609 included.
1.9.2602.24 and the Windows SDK 10.0.28000.0's 1.9.2602.17 validate the module and ship it.
v1.9.2609 (1.9.2609.5, 01b62ad47; shaped-core's fetched dxc, and the Vulkan SDK 1.4.363.1's) refuses it in its validator: `Int type 'i33' has an invalid width`.
So on 1.9.2609 the shape is a compile error rather than a module a driver meets.
v1.10.2611 (1.10.2611.19, b6a4228f9) behaves as 1.9.2609, every row alike; measured on 2026-12-04.
**Crashes:** from 1.9.2602's output, the pinned WARP 1.0.21 (`Microsoft.Direct3D.WARP` from NuGet), with an access violation while it compiles the compute pipeline.
**Found by:** `inclusive_ranges.sgl` in shaped-graphics' differential corpus, on the Windows Clang CI job's DXC route.

## What happens

A loop that sums its own counter is replaced by LLVM's loop passes with the closed form `n * (n - 1) / 2`.
LLVM computes that product in one bit more than the counter, so the 32-bit sum becomes an `i33` multiply and shift:

```llvm
%8 = zext i32 %7 to i33
%10 = zext i32 %9 to i33
%11 = mul i33 %8, %10
%12 = lshr i33 %11, 1
%13 = trunc i33 %12 to i32
```

DXIL's integer types are i1, i8, i16, i32 and i64, and DXC's legalization leaves the i33 in place.
WARP's JIT then reads the `lshr`'s i33 operand as a float constant and faults:

```
d3d10warp!llvm::APFloat::bitcastToAPInt
d3d10warp!llvm::APFloat::convertToDouble
d3d10warp!ShaderJIT::ReadOperandDXIL
d3d10warp!ShaderJIT::ReadVectorOperandDXIL
d3d10warp!ShaderJIT::Implement_DXIL_LShr
d3d10warp!ShaderJIT::ParseSubroutineDXIL
...
d3d10warp!ComputePipelineShaderJIT::Translate
```

## Why it is not our bug

`shader.hlsl` is a plain HLSL compute shader with one loop, no include, and nothing of ours.
DXC's own newer validator refuses the module DXC wrote, naming the i33, so the DXIL is invalid whatever the input.
The lowering is the bug, not the validator: v1.9.2609 writes the same i33 and only stops shipping it.
`run.py` compiles it once per row, each changing one ingredient, with validation off (`-Vd`), and lists the integer widths DXIL does not have.
Where it finds one, it compiles again with validation on, for the validator's verdict:

| row | 1.9.2602.24 and 1.9.2602.17 | 1.9.2609 |
|---|---|---|
| as written, `cs_6_0 -O3` | writes i33, validator accepts | writes i33, validator refuses |
| `cs_6_6 -O3` | writes i33, validator accepts | writes i33, validator refuses |
| `cs_6_0 -O1` | writes i33, validator accepts | writes i33, validator refuses |
| `cs_6_0 -Od` | legal types only | legal types only |
| a `uint` counter | writes i33, validator accepts | writes i33, validator refuses |
| `sum = sum * 3 + k`, which has no closed form | legal types only | legal types only |
| `sum += 1`, a closed form of degree one | legal types only | legal types only |

So the trigger is a sum whose closed form is quadratic in the trip count, under optimization; the counter's signedness and the shader model do not matter.

The crash itself was measured on CI only, where the pinned WARP runs every dx12 test.
It is not reduced to a standalone D3D12 program, because the pinned WARP is fetched on request under its own license terms.
The evidence is the faulting frame, an `lshr` read as a float, and the timing: the first red run was the first with the corpus file that holds the loop.
Its module is the only one in the corpus whose DXC output holds a width DXIL lacks.

## Reproducing it

    uv run run.py

It finds `$DXC` (one path, or several separated by the path separator), shaped-core's fetched dxc, the newest Windows SDK's and the one on `PATH`, and prints the table for each.
It exits 1 when any of them writes an illegal width for the shader as written, whatever its validator says, 0 when none does, and 2 when it finds no dxc.

## What we do about it in the tree

SGL's HLSL for dx12 writes such a sum through `min` with its type's largest value, an identity LLVM cannot see through, so DXC keeps the loop.
It does so only where the step is built of locals and literals by `+`, `-`, `*`, `<<` and `as`, the shapes LLVM can turn into a polynomial, so a sum of loads or calls costs nothing.
That is EMIT-302 in [emitting.md](../../../libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md).
`needs_dxc_closed_form_workaround` in [text_writer.cc](../../../libs/graphics/shaped-graphics-language/src/shaped-graphics-language/emit/impl/text_writer.cc) decides it.
[sgl_compiler-test.cc](../../../libs/graphics/shaped-shader-library/tests/sgl_compiler-test.cc) compiles sums of each integer width through DXC and reads the DXIL's types back:
`slib sgl compiler - a loop's sum reaches DXIL through DXC in DXIL's integer types (EMIT-302)`.
The differential corpus's [inclusive_ranges.sgl](../../../libs/graphics/shaped-graphics/tests/differential/corpus/inclusive_ranges.sgl), which first met the crash, runs the shape on CI's WARP.

HLSL written by hand still meets it, since nothing rewrites a shader's text but SGL's writer.
SGL's own DXIL never goes through DXC and is not affected.

## What to re-check after a DXC update

Run `uv run run.py`.
A dxc whose validator refuses the module, as 1.9.2609's does, turns the WARP crash into a compile error, which is no fix.
Once it exits 0, EMIT-302 is no longer needed, and its `min` may go.

## Draft upstream report

Posted as a comment on https://github.com/microsoft/DirectXShaderCompiler/issues/5059, which already reported the i33 in 2023, rather than as a new issue.

**Title:** A loop summing its counter is written with an i33 closed form (still in v1.9.2609, whose validator now refuses it)

**Description**

At `-O1` and above, a loop that sums its counter is replaced by `n * (n - 1) / 2` computed in `i33`, which DXIL does not allow.
DXC 1.9.2602's validator accepts the module, and WARP crashes compiling it.
v1.9.2609 still writes the same i33, and its validator refuses it with `Int type 'i33' has an invalid width`, so a valid shader no longer compiles.

**Steps to reproduce**

```hlsl
RWStructuredBuffer<int> buf : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    int n = buf[id.x];
    int sum = 0;
    for (int k = 0; k < n; ++k)
        sum += k;
    buf[id.x] = sum;
}
```

```
dxc -T cs_6_0 -E main -Vd repro.hlsl -Fc out.ll
```

**Actual behavior**

`out.ll` holds `zext i32 ... to i33`, `mul i33`, `lshr i33` and `trunc i33 ... to i32`.

**Expected behavior**

Only DXIL's integer types, as at `-Od`, and the shader compiling with validation on.

**Environment**

- DXC: v1.9.2609 (1.9.2609.5, 01b62ad47) writes it and refuses it; 1.9.2602.24 (d355aa836) and the Windows SDK 10.0.28000.0's 1.9.2602.17 write it and validate it.
- Host: Windows 11 x64.

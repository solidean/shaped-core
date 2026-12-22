# DXC: a short circuit over a struct copied out of a constant buffer crashes the compiler

**Status:** open, filed with DXC; SGL's HLSL writes around it (EMIT-297).
**Filed:** DXC issue 9189, <https://github.com/microsoft/DirectXShaderCompiler/issues/9189>, on 2026-12-04, from the draft below with Compiler Explorer's link added; public.
**Affects:** DXIL at `ps_6_6` and above, from every DXC tried:
1.9.2602.24 (shaped-core's fetched dxc), 1.9.2607 (1.9.0.5402) and 1.9.2609.5 (released 2026-09-29);
the Vulkan SDK 1.4.363.0's build of that same commit, 1.10.2605.37 (the Shader Model 6.10 preview) and 1.8.2502.11 (Windows SDK 10.0.26100.0).
v1.10.2611 (1.10.2611.19, b6a4228f9), released 2026-12-02, crashes the same, every row of the table below alike; measured on 2026-12-04.
**Found by:** a project's G-buffer pixel shader, compiled from SGL's HLSL text through DXC.

## What happens

A pixel shader computes one short circuit, then copies a struct whole out of a constant buffer, then reads a member of the copy in the right operand of a second short circuit:

```hlsl
struct Settings
{
    int mode;
};
ConstantBuffer<Settings> settings : register(b0);

float4 main(uint kind : KIND) : SV_Target
{
    bool selected = kind == 3 || kind == 8;
    Settings copy = settings;
    return selected && copy.mode > 0;
}
```

DXC stops with an internal error and writes nothing:

```
error: llvm::cast<X>() argument of incompatible type!
```

## Why it is not our bug

The shader is valid HLSL 2021 and uses nothing but a constant buffer, a struct copy and two `&&`/`||`.
It is the whole reproduction, with no include, and an internal cast assertion is a compiler defect whatever the input.
`shader.hlsl` holds it, every ingredient a macro that `run.py` varies:

| row | result |
|---|---|
| as written, `ps_6_6 -O3` | crashes |
| `ps_6_6 -O1`, and every shader model from 6.6 to 6.9 | crashes |
| `ps_6_0` to `ps_6_5 -O3` | compiles |
| `ps_6_6 -Od` (and `-O0`) | compiles |
| `-HV 2018`, where `&&` evaluates both operands | compiles |
| `-spirv` | compiles |
| the first short circuit a plain comparison, `kind == 3` | compiles |
| the first written `or(kind == 3, kind == 8)` | compiles |
| the copy ahead of the first short circuit | compiles |
| the member read in place, `settings.mode` | compiles |
| the member copied alone, `int mode = settings.mode` | compiles |
| the second written `and(selected, copy.mode > 0)` | compiles |
| the second an `\|\|` | compiles |
| the struct in a `cbuffer` block rather than `ConstantBuffer<T>` | crashes |
| the struct an element of a `StructuredBuffer` | compiles |

All six DXC builds give the same table (but the Windows SDK's, which has no SPIR-V backend for the `-spirv` row).

So each remaining piece is needed:

- **The first short circuit** is control flow ahead of the copy: a plain comparison, or `or()`, which DXC's front end lowers without a branch, hides the crash.
- **The copy after it**: moved ahead of the first short circuit, the copy no longer sits in a block the branch created.
- **A whole-struct copy out of constant memory**: reading the member in place or copying the scalar alone compiles.
  So does the same copy out of a structured buffer, while a `cbuffer` block's struct crashes like `ConstantBuffer<T>`'s.
- **The second short circuit an `&&` reading the copy**: an `||` there, or `and()`, compiles.
- **HLSL 2021's short circuits under optimization at shader model 6.6 or above**: `-HV 2018`, which evaluates both operands, `-Od` and shader model 6.5 compile, as does the SPIR-V backend.

Shader model 6.6 is where DXIL starts annotating resource handles.
That suggests the pass lowering the copy of a constant buffer's struct meets a value of a type it does not expect, once the branches have split the copy's block.
That is a guess from the matrix, not a reading of DXC's source.

## Reproducing it

    uv run run.py

It finds `$DXC` (one path, or several separated by the path separator), shaped-core's fetched dxc, the newest Windows SDK's and the one on `PATH`, and prints the table for each.
It exits 1 when any of them crashes on the shader as written, 0 when none does, and 2 when it finds no dxc.
The newer releases were measured from their GitHub release zips, extracted to a scratch folder and named through `$DXC`, without installing anything.

## What we do about it in the tree

SGL's HLSL text writes `and(a, b)` and `or(a, b)` wherever the right operand is pure, so evaluating it regardless means the same as the short circuit.
That is EMIT-297 in [emitting.md](../../../libs/graphics/shaped-graphics-language/docs/spec/semantics/emitting.md).
`is_pure_operand` in [text_writer.cc](../../../libs/graphics/shaped-graphics-language/src/shaped-graphics-language/emit/impl/text_writer.cc) decides it.
The crash's right operand is a member of a constant block's struct, which is pure, so the shape no longer reaches DXC.
A right operand that may have no value, such as a division or a buffer element, keeps `&&`; such an operand over a struct copy may still meet the crash, and nothing in the tree has yet.
SGL's own DXIL and SPIR-V never go through DXC and are not affected.
[sgl_compiler-test.cc](../../../libs/graphics/shaped-shader-library/tests/sgl_compiler-test.cc) compiles the shape from SGL through DXC:
`slib sgl compiler - the short circuits DXC crashes on as && compile through every edge`.

## What to re-check after a DXC update

Run `uv run run.py`.
Once it exits 0, EMIT-297 is no longer needed for the crash, though its `and()` stays correct; whether to keep it is then a question of what the text should read like, not of this bug.

## Draft upstream report

Filed as https://github.com/microsoft/DirectXShaderCompiler/issues/9189, with DXC's bug template's sections, v1.10.2611 as its version and a Compiler Explorer link.

**Title:** Crash "llvm::cast<X>() argument of incompatible type" on `&&` over a struct copied from a constant buffer after another short circuit (SM 6.6+)

**Description**

DXC hits an internal cast assertion and produces no output for the shader below, at shader model 6.6 and above with optimization on.
The shader computes one short circuit, then copies a struct out of a constant buffer, then reads a member of the copy in the right operand of a second `&&`.

**Steps to reproduce**

`repro.hlsl`:

```hlsl
struct Settings
{
    int mode;
};
ConstantBuffer<Settings> settings : register(b0);

float4 main(uint kind : KIND) : SV_Target
{
    bool selected = kind == 3 || kind == 8;
    Settings copy = settings;
    return selected && copy.mode > 0;
}
```

```
dxc -T ps_6_6 -E main repro.hlsl
```

**Actual behavior**

```
error: llvm::cast<X>() argument of incompatible type!
```

No DXIL is written.

**Expected behavior**

The shader compiles, as it does at `ps_6_5` or with `-Od`.

**What changes the outcome** (each row changes one thing):

- Crashes: `-O1` and `-O3`; `ps_6_6` through `ps_6_9`; the struct in a `cbuffer` block instead of `ConstantBuffer<T>`.
- Compiles: `ps_6_5` and below; `-Od`; `-HV 2018`; `-spirv`.
- Compiles: the first short circuit replaced by a plain comparison or by `or(kind == 3, kind == 8)`, or the copy moved above it.
- Compiles: reading `settings.mode` directly; copying only `int mode = settings.mode`; the struct read from a `StructuredBuffer<Settings>`.
- Compiles: the second operator `||`, or `and(selected, copy.mode > 0)`.

**Environment**

- DXC: v1.9.2609 release (dxcompiler 1.9.2609.5, 01b62ad47); also reproduces with v1.9.2607, v1.9.2602.24, v1.10.2605.37 (preview) and the Windows SDK 10.0.26100.0's 1.8.2502.11.
- Host: Windows 11 x64.

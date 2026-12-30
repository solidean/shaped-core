# AMD D3D12: after an inline ray query, loads through a nonuniform buffer index in branches lanes take apart hang the GPU

**Status:** reproduced standalone and minimized, not yet filed.
Worked around in SGL's DXIL writer, where sg's dx12 backend reports `sg::feature::ray_query_load_workaround`, which it does on AMD hardware alone.
There `flatten_branches` reads such a load beside its branch rather than in it, in a program that traces a ray query
([passes.hh](../../../libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/passes.hh), `load_speculation`).
Every other device keeps the branch as written, and a compile that traced records that it consulted the feature, so a shader cache keys by it.
`ray-query-loads-ir-test.cc` holds both.

**Component:** AMD D3D12 driver 32.0.32029.2010 (Adrenalin 26.11.2), Radeon RX 9070 XT (RDNA 4), on the Agility SDK 1.620.
26.11.2 was AMD's newest release on 2026-12-04, as [amd-d3d12-ray-query-in-vertex-shader-hangs](../amd-d3d12-ray-query-in-vertex-shader-hangs/readme.md) records;
it was not checked again for this entry.

**Found by:** a renderer whose meshes took a third vertex format, packed, beside full and compact ones.
Its first bounce of light lost the device within seconds in a scene of many such meshes, every run.

## What happens

The device is removed with `DXGI_ERROR_DEVICE_HUNG`, a TDR; on the renderer, DRED reported a page fault at an address within no allocation of the program's, live or freed.
The kernel is one compute shader of 64 lanes a group, written in SGL and compiled by SGL's own DXIL writer:

- each lane traces a ray by an inline query, every candidate accepted;
- where it hits, it reads three vertices' colors of a mesh a hash picks, through the record of a mesh table naming the mesh's page of vertices and its format;
- each read branches on the format, packed, compact or full, around a `rawBufferLoad` through a nonuniform index into one array of 8192 raw buffers.

Each such load is valid on its own: every index names a live buffer, every offset lies inside it, and the work takes about a millisecond where it completes.
DXC's validator accepts the container, and WARP runs it, computing what its branchless form computes, bit for bit.

## The matrix

`repro.exe` runs one container for 65,536 lanes four times over 256 instances; `run.py --hang` drives it, three runs of the container that hangs.
Every container is compiled from [shader.sgl](shader.sgl) or a variant of it the row names, by SGL's own DXIL writer or by DXC from SGL's HLSL.

| container | what it is | RX 9070 XT | WARP |
|---|---|---|---|
| `branching_sgl` | shader.sgl, SGL's DXIL | **hangs, 3 runs of 3** | completes |
| `branching_dxc_od` | the same source, through DXC at `-Od` | **hangs, 3 runs of 3** | completes, as `branching_sgl` |
| `branching_dxc` | the same source, through DXC at `-O3` | completes | completes, to another hash, which was not looked into |
| `hoisted_dxc` | DXC, the buffer's handle taken once before the branches, as SGL's DXIL takes it | completes | completes |
| `branchless_sgl` | SGL's DXIL, each color loaded unconditionally and decoded by the format | completes | completes, as `branching_sgl` |
| `one_corner_sgl` | SGL's DXIL, one corner's color instead of three | completes | completes |
| `no_trace_sgl` | SGL's DXIL, the same reads with no ray traced before them | completes | completes |
| `workaround_sgl` | shader.sgl, SGL's DXIL under `ray_query_load_workaround`: 4 conditional branches where `branching_sgl` has 11 | completes, 3 runs of 3 | completes, as `branching_sgl` |

Measured beside it, each on the RX 9070 XT:

- **The ray query is needed, but not its result.** The reads take their mesh from a hash and only wait on `is_hit`; with no trace at all they never hang, even at 262,144 lanes.
- **It needs enough work in flight.** The same container completed at 4,096 and 8,192 lanes every time, and hung at 16,384 in two runs of three.
- **The reads vary.** Three corners' colors hang; so do colors with uvs, and positions, normals and colors together.
  Positions alone, positions with normals, uvs alone, one corner's color and one material word complete.
  A color read is the one that decodes RGB9E5 through `exp2` on the packed branch, beside a three-word load on the full one.
- **Not the handle's placement alone.** SGL takes the nonuniform handle once, before the branches; DXC taking it there too (`hoisted_dxc`) still completes.
- **The branches are the trigger, whoever writes them.** DXC at `-O1` and above unswitches the three corners' branches into one and completes;
  at `-Od` it keeps them, and its container hangs as SGL's does.
  With every load beside its branch, `branchless_sgl` and `workaround_sgl`, none has hung.

## Why it is not our bug

The container is valid DXIL by DXC's validator, `repro_validate.cc` here, which `run.py` runs over every container first.
Every load reads a live buffer within its bounds, so robust access would read zeros past the end, and there is no end to read past.
WARP runs it and agrees with its branchless form, so it means what it says; the AMD device runs that branchless form, which reads the same words, and the same source through DXC at `-O3`.
DXC's own container hangs too where it keeps the branches, at `-Od`, so the trigger is the shape of the code, not SGL's writer.

## Reproduce

    uv run run.py            # the containers that complete, on the first AMD adapter and on WARP
    uv run run.py --hang     # and the two that hang, three times each: it resets the GPU for every process

It needs clang-cl on the PATH, and for the validator DXC from `extern/dxc`.

## How the containers were made

    uv run dev.py run sgl -- emit shader.sgl --entry main --target dxil --dxil branching_sgl.dxil --device-feature ray_query --device-feature binding_arrays
    uv run dev.py run sgl -- emit shader.sgl --entry main --target dxil --dxil workaround_sgl.dxil --device-feature ray_query --device-feature binding_arrays --device-feature ray_query_load_workaround
    uv run dev.py run sgl -- emit shader.sgl --entry main --target hlsl-dx12 > shader.hlsl
    dxc -T cs_6_6 -E main -O3 shader.hlsl -Fo branching_dxc.dxil      # and -Od for branching_dxc_od.dxil

The other rows are hand-edited variants of shader.sgl, compiled alike.

## After a driver update

Run `uv run run.py --hang`.
Once it reports not reproduced on a driver, give `ray_query_load_workaround` an upper driver release in sg's dx12 backend, so later drivers keep the branches.
Exit 1 is reproduced, 0 not, 2 inconclusive.

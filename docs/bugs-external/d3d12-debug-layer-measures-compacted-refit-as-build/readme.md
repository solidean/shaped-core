# D3D12 debug layer: a compacted structure's update in place is reported as writing past its buffer

**Status:** reproduced standalone on Windows' own debug layer, and fixed in the Agility SDK's; not filed upstream.
On the system runtime, sg's dx12 backend drops that one message while it records such a refit.
**Affects:** the system's D3D12 debug layer 10.0.26100.10068, on every adapter tried.
It is the layer's defect, so the runtime decides it and no driver version does.
The Agility SDK's layers 1.619.6, 1.620.1 and 1.621.0, and the 1.722.0 preview's, are right on the same adapters.
Those adapters are an RTX 5080 (driver 32.0.16.2147), an Arc B580 (32.0.101.9175), an AMD Radeon iGPU (32.0.21045.29003) and WARP 10.0.26100.10248.
**Found by:** `sg - a compacted BLAS built to be refit is refit as its source is`, failing on the Arc B580 alone.

## What happens

`repro.cc` builds a bottom-level structure with `ALLOW_UPDATE` and `ALLOW_COMPACTION`.
It copies the structure compacted, into a buffer of exactly its compacted size, and updates the copy in place.
The debug layer raises `BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INVALID` (1158):

```
ID3D12CommandList::BuildRaytracingAccelerationStructure: pDesc->DestAccelerationStructureData + SizeInBytes - 1 (...)
exceeds end of the virtual address range of Resource (...)
```

The `SizeInBytes` it adds is the prebuild query's `ResultDataMaxSizeInBytes`, what a fresh build of the geometry asks for.

```
adapter         triangles  a build asks  compacted copy  update of the copy
--------------  ---------  ------------  --------------  ------------------
RTX 5080                2         2,560           2,560  ok
RTX 5080            1,000        67,840          57,984  reported
Arc B580                2           704             512  reported
Arc B580            1,000       159,424          82,112  reported
AMD iGPU                2           916             788  reported
AMD iGPU            1,000       163,116         133,036  reported
WARP                    2           236             216  reported
WARP                1,000       127,980         115,984  reported
```

It is reported exactly where compaction saves anything.
Two triangles save nothing on NVIDIA, which is why the test failed on Intel alone.

## Why it is not our bug

`repro.cc` is D3D12 and the C++ standard library.
Two controls raise nothing on any adapter: the same copy in a buffer of a build's size, and the structure nothing compacted.
A third, a fresh build into the copy's buffer, is reported by every layer, rightly; it is recorded and never submitted.
So the Agility SDK's layers still check the size, and take the update's for what it is.

The [DXR spec](https://github.com/microsoft/DirectX-Specs/blob/master/d3d/Raytracing.md) sizes an update by its source, not by a build.
Of `PERFORM_UPDATE` it says "The memory requirement for the output acceleration structure is the same as in the input acceleration structure."
Its general tips say that "compaction and update are not mutually exclusive".
It never spells out the size for an update of a compacted copy, so that step is our reading of the two.

The update itself works: no device is removed, and sg's test traces the moved triangles where they should be.

## Reproducing it

    uv run run.py                                    # Windows' own runtime and debug layer
    uv run run.py ../../../extern/agility/.install/bin   # the Agility SDK's, where it was fetched

Windows' layer needs the Graphics Tools feature.
It exits 1 when only the compacted copy's update is reported, 0 when no update is, and 2 when the run is inconclusive.

## What we do about it in the tree

`compacted_refit_scope` in `dx12_debug_layer.hh` drops the message on the thread that records the refit of a compacted BLAS.
It stays closed on the Agility SDK's runtime, whose layer needs no help.
`dx12_context.create.cc` matches the id and the text, since every invalid build shares the id.
`refit_blas` checks the geometry against the build's before that, so a refit that would outgrow its structure still fails.

`sg - a compacted BLAS built to be refit is refit as its source is` holds it, with enough triangles for compaction to save memory on every vendor.

## What to re-check after a runtime update

Nothing by hand: `dx12-compacted-refit-layer-test.cc` refits a compacted structure outside the scope, and holds both layers to what was measured.

- **On the system runtime** it fails once Windows' layer stops reporting the refit, and names the layer's version.
  Then `compacted_refit_scope` may go, with the test and this directory.
  Machines on an older Windows would see the message again, so it may also wait until they are updated.
- **On the Agility SDK's** it fails if the report comes back.
- It skips where the debug layer is missing, and where a system layer older than 10.0.26100.10068 is silent.

---
created: 2026-12-10
refs:
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_raytracing.cc
  - file: libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_barrier.cc
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/barrier/resource_access.hh
---

# dx12 orders acceleration-structure copies and postbuild info as builds, not in their own sync scopes

sg has one stage for everything that touches an acceleration structure outside a shader, `pipeline_stage_flag::accel_build`.
dx12's barrier translation maps it to `D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE` alone (`d3d12_sync_from` in `dx12_barrier.cc`).
Two operations that are no builds are tracked as builds all the same:

- `raytracing_compact_blas` tracks `CopyRaytracingAccelerationStructure`'s source and result at `accel_build`;
  the enhanced-barrier spec runs that copy in `D3D12_BARRIER_SYNC_COPY_RAYTRACING_ACCELERATION_STRUCTURE`.
- `raytracing_write_compacted_sizes` tracks `EmitRaytracingAccelerationStructurePostbuildInfo`'s structure and destination at `accel_build`;
  the spec runs it in `D3D12_BARRIER_SYNC_EMIT_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO`.

A barrier after either then waits on the build scope, which the spec does not promise covers the copy or the emit.
AMD and NVIDIA order them right regardless; a driver that keys its waits on the scope would not.

Measured: this is not what breaks Intel's dx12 after a compacted copy.
There, a buffer barrier syncing from the copy scope, or from `SYNC_ALL`, fails just as the build scope does:
[intel-d3d12-enhanced-barrier-after-acceleration-structure-copy-ignored](../../../../../docs/bugs-external/intel-d3d12-enhanced-barrier-after-acceleration-structure-copy-ignored/readme.md),
which sg works around with a legacy UAV barrier.

The fix wants a stage per operation, or a translation that knows which operation a declaration belongs to.
Vulkan has the same split, `VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_COPY_BIT_KHR` beside the build stage, though there a copy may still sync as a build.

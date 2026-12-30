// dx12_raytracing: ray-tracing acceleration-structure builds (cmd.raytracing).
// Translates the backend-neutral geometry / instance inputs to DXR descs, sizes the result from a prebuild query, and records the build via ID3D12GraphicsCommandList4.
// See libs/graphics/shaped-graphics/docs/concepts/acceleration-structures.md.

#include <clean-core/common/assertf.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <shaped-graphics/backends/dx12/dx12_acceleration_structure.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_debug_layer.hh>
#include <shaped-graphics/backends/dx12/dx12_runtime.hh>
#include <shaped-graphics/context/impl/device_lifecycle.hh>
#include <shaped-graphics/raytracing/blas_table.hh>

#include <type_traits>

namespace sg::backend::dx12
{
namespace
{
[[nodiscard]] D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS to_dxr_build_flags(sg::accel_build_flags f)
{
    CC_ASSERT(!f.has_all(sg::accel_build_flag::fast_trace | sg::accel_build_flag::fast_build),
              "fast_trace and fast_build are mutually exclusive");
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS out = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_NONE;
    if (f.has(sg::accel_build_flag::fast_trace))
        out |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
    if (f.has(sg::accel_build_flag::fast_build))
        out |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_BUILD;
    if (f.has(sg::accel_build_flag::allow_update))
        out |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_UPDATE;
    if (f.has(sg::accel_build_flag::allow_compaction))
        out |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_ALLOW_COMPACTION;
    if (f.has(sg::accel_build_flag::minimize_memory))
        out |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_MINIMIZE_MEMORY;
    return out;
}

// Downcast + validate a build-input buffer, returning its dx12_buffer (asserts on the common misuses).
[[nodiscard]] dx12_buffer_handle require_build_input(sg::raw_buffer_handle const& buffer, char const* what)
{
    CC_ASSERT(buffer != nullptr, "acceleration-structure build input buffer is null");
    auto const b = std::dynamic_pointer_cast<dx12_buffer const>(buffer);
    CC_ASSERT(b != nullptr, "build input buffer is not a dx12 buffer");
    CC_ASSERT(!b->is_expired(), "build input buffer is a transient buffer used past its epoch (expired)");
    CC_ASSERT(b->usage().has(sg::buffer_usage::accel_structure_build_input),
              "acceleration-structure build input buffer must have buffer_usage::accel_structure_build_input");
    (void)what;
    return b;
}

/// A BLAS's DXR geometry: its descs, the buffers its build reads, and the micromaps it reads as acceleration structures.
/// The OMM descs a geometry points at live beside them, reserved up front so no pointer into them moves.
struct blas_geometry
{
    cc::vector<D3D12_RAYTRACING_GEOMETRY_DESC> descs;
    cc::vector<dx12_buffer_handle> inputs;
    cc::vector<dx12_buffer_handle> micromaps;
#if SG_HAS_AGILITY
    cc::vector<D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC> omm_triangles;
    cc::vector<D3D12_RAYTRACING_GEOMETRY_OMM_LINKAGE_DESC> omm_linkages;
#endif
};

/// `geometries` as DXR descs into `out`, which the build and the size query share: the sizes are the build's because the descs are.
void describe_triangles(cc::span<sg::blas_triangles const> geometries, blas_geometry& out)
{
    out.descs.reserve(geometries.size());
#if SG_HAS_AGILITY
    out.omm_triangles.reserve(geometries.size());
    out.omm_linkages.reserve(geometries.size());
#endif

    for (auto const& g : geometries)
    {
        CC_ASSERT(g.vertex_count > 0, "triangle geometry needs a positive vertex_count");
        CC_ASSERT(g.vertex_stride_in_bytes > 0, "triangle geometry needs a positive vertex_stride_in_bytes");
        auto const verts = require_build_input(g.vertices, "vertices");
        out.inputs.push_back(verts);

        D3D12_RAYTRACING_GEOMETRY_DESC d = {};
        d.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        d.Flags = g.is_opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        d.Triangles.VertexBuffer.StartAddress = verts->gpu_virtual_address() + UINT64(g.vertex_offset_in_bytes);
        d.Triangles.VertexBuffer.StrideInBytes = UINT64(g.vertex_stride_in_bytes);
        d.Triangles.VertexCount = UINT(g.vertex_count);
        d.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;

        if (g.indices != nullptr)
        {
            CC_ASSERT(g.index_count > 0 && g.index_count % 3 == 0, "indexed triangles need index_count > 0 and a "
                                                                   "multiple of 3");
            auto const idx = require_build_input(g.indices, "indices");
            out.inputs.push_back(idx);
            d.Triangles.IndexBuffer = idx->gpu_virtual_address() + UINT64(g.index_offset_in_bytes);
            d.Triangles.IndexCount = UINT(g.index_count);
            d.Triangles.IndexFormat
                = g.index_type == sg::index_format::uint16 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
        }
        else
        {
            CC_ASSERT(g.vertex_count % 3 == 0, "non-indexed triangles need vertex_count to be a multiple of 3");
        }

        if (g.transform != nullptr)
        {
            auto const tf = require_build_input(g.transform, "transform");
            out.inputs.push_back(tf);
            d.Triangles.Transform3x4 = tf->gpu_virtual_address() + UINT64(g.transform_offset_in_bytes);
        }

        if (g.micromap != nullptr)
        {
#if SG_HAS_AGILITY
            auto const* const mm = dynamic_cast<dx12_micromap const*>(g.micromap.get());
            CC_ASSERT(mm != nullptr, "blas_triangles.micromap is not a dx12 micromap");
            auto const indices = require_build_input(g.micromap_indices, "micromap indices");
            out.inputs.push_back(indices);
            auto const wide = g.micromap_index_type == sg::index_format::uint32;
            out.omm_triangles.push_back(d.Triangles);
            out.omm_linkages.push_back({
                .OpacityMicromapIndexBuffer
                = {.StartAddress = indices->gpu_virtual_address() + UINT64(g.micromap_indices_offset_in_bytes),
                   .StrideInBytes = UINT64(wide ? 4 : 2)},
                .OpacityMicromapIndexFormat = wide ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT,
                .OpacityMicromapBaseLocation = 0,
                .OpacityMicromapArray = mm->_dx12_storage->gpu_virtual_address(),
            });
            out.micromaps.push_back(mm->_dx12_storage);
            d.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_OMM_TRIANGLES;
            d.OmmTriangles = {.pTriangles = &out.omm_triangles.back(), .pOmmLinkage = &out.omm_linkages.back()};
#else
            CC_UNREACHABLE("micromaps are DXR 1.2's, which only the Agility SDK carries, and this build has none");
#endif
        }

        out.descs.push_back(d);
    }
}

/// `geometries` as DXR descs into `out`, as describe_triangles does.
void describe_aabbs(cc::span<sg::blas_aabbs const> geometries, blas_geometry& out)
{
    out.descs.reserve(geometries.size());
    for (auto const& g : geometries)
    {
        CC_ASSERT(g.aabb_count > 0, "procedural geometry needs a positive aabb_count");
        CC_ASSERT(g.aabb_stride_in_bytes > 0 && g.aabb_stride_in_bytes % 8 == 0, "aabb_stride_in_bytes must be "
                                                                                 "positive and a multiple of 8");
        auto const aabbs = require_build_input(g.aabbs, "aabbs");
        out.inputs.push_back(aabbs);

        D3D12_RAYTRACING_GEOMETRY_DESC d = {};
        d.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_PROCEDURAL_PRIMITIVE_AABBS;
        d.Flags = g.is_opaque ? D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE : D3D12_RAYTRACING_GEOMETRY_FLAG_NONE;
        d.AABBs.AABBCount = UINT64(g.aabb_count);
        d.AABBs.AABBs.StartAddress = aabbs->gpu_virtual_address() + UINT64(g.aabb_offset_in_bytes);
        d.AABBs.AABBs.StrideInBytes = UINT64(g.aabb_stride_in_bytes);
        out.descs.push_back(d);
    }
}

[[nodiscard]] D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS blas_inputs_of(
    cc::span<D3D12_RAYTRACING_GEOMETRY_DESC const> descs,
    sg::accel_build_flags flags)
{
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.Flags = to_dxr_build_flags(flags);
    inputs.NumDescs = UINT(descs.size());
    inputs.pGeometryDescs = descs.data();
    return inputs;
}

[[nodiscard]] D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild_of(
    ID3D12Device* device,
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS const& inputs)
{
    // Query the DXR interface outside the assert: its out-param is a side effect an asserts-off build would compile out.
    ComPtr<ID3D12Device5> device5;
    [[maybe_unused]] HRESULT const device5_hr = device->QueryInterface(IID_PPV_ARGS(&device5));
    CC_ASSERT(SUCCEEDED(device5_hr) && device5, "ID3D12Device5 unavailable (SDK/driver too old for DXR)");
    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild = {};
    {
        // A ray-tracing driver call; see shaped-graphics/context/impl/device_lifecycle.hh.
        sg::impl::raytracing_driver_hold const driver_guard;
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
    }
    CC_ASSERT(prebuild.ResultDataMaxSizeInBytes > 0, "prebuild reported a zero-size result");
    return prebuild;
}

[[nodiscard]] sg::blas_build_sizes sizes_of(D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO const& prebuild)
{
    return {.storage_in_bytes = isize(prebuild.ResultDataMaxSizeInBytes),
            .build_scratch_in_bytes = isize(prebuild.ScratchDataSizeInBytes),
            .update_scratch_in_bytes = isize(prebuild.UpdateScratchDataSizeInBytes)};
}

#if SG_HAS_AGILITY
/// A micromap array's DXR inputs, which the build and the size query share: the inputs point at the array, the array at the histogram,
/// so it is filled in place and never moved; and the buffers the build reads.
struct micromap_geometry
{
    cc::vector<D3D12_RAYTRACING_OPACITY_MICROMAP_HISTOGRAM_ENTRY> histogram;
    D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC array = {};
    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
    dx12_buffer_handle states;
    dx12_buffer_handle descriptors;
};

void describe_micromap(sg::micromap_triangles const& triangles, micromap_geometry& out)
{
    out.states = require_build_input(triangles.states, "micromap states");
    out.descriptors = require_build_input(triangles.descriptors, "micromap descriptors");
    for (auto const& u : triangles.usage)
    {
        CC_ASSERTF(u.subdivision_level <= D3D12_RAYTRACING_OPACITY_MICROMAP_OC1_MAX_SUBDIVISION_LEVEL,
                   "micromap subdivision level {} exceeds DXR's limit of {}", u.subdivision_level,
                   D3D12_RAYTRACING_OPACITY_MICROMAP_OC1_MAX_SUBDIVISION_LEVEL);
        out.histogram.push_back({.Count = UINT(u.count),
                                 .SubdivisionLevel = UINT(u.subdivision_level),
                                 .Format = D3D12_RAYTRACING_OPACITY_MICROMAP_FORMAT(u.format)});
    }
    // sg's descriptor is DXR's own record, so the descriptor buffer is read as it is
    out.array = D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_DESC{
        .NumOmmHistogramEntries = UINT(out.histogram.size()),
        .pOmmHistogram = out.histogram.data(),
        .InputBuffer = out.states->gpu_virtual_address() + UINT64(triangles.states_offset_in_bytes),
        .PerOmmDescs
        = {.StartAddress = out.descriptors->gpu_virtual_address() + UINT64(triangles.descriptors_offset_in_bytes),
           .StrideInBytes = sizeof(sg::micromap_descriptor)},
    };
    out.inputs = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS{
        .Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_OPACITY_MICROMAP_ARRAY,
        .Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE,
        .NumDescs = 1,
        .DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY,
        .pOpacityMicromapArrayDesc = &out.array,
    };
}
#endif
} // namespace

bool dx12_command_list::raytracing_is_supported() const
{
    return _ctx.supports(sg::feature::ray_query) || _ctx.supports(sg::feature::raytracing_pipeline);
}

sg::blas_handle dx12_command_list::build_blas_common(cc::span<D3D12_RAYTRACING_GEOMETRY_DESC const> geometry_descs,
                                                     cc::span<dx12_buffer_handle const> input_buffers,
                                                     sg::accel_build_flags flags,
                                                     int geometry_count,
                                                     sg::allocation_info const& storage)
{
    CC_ASSERT(_ctx.supports_raytracing(), "ray tracing is not supported on this device (check "
                                          "cmd.raytracing.is_supported())");
    CC_ASSERT(!geometry_descs.empty(), "build_blas needs at least one geometry");

    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    auto const inputs = blas_inputs_of(geometry_descs, flags);
    auto const prebuild = prebuild_of(_ctx._device.Get(), inputs);
    CC_ASSERT(storage.is_dedicated() || storage.size_in_bytes >= isize(prebuild.ResultDataMaxSizeInBytes),
              "build_blas: the storage placed for it holds less than blas_build_sizes_for reports");

    // Persistent result (across-epoch), where `storage` places it + transient scratch (recycled once its epoch retires).
    // A refit reads and writes the result, and the compacted size's query reads it, which the Agility runtime allows
    // only a buffer marked as a structure.
    auto const result_size = isize(prebuild.ResultDataMaxSizeInBytes);
    auto const result_raw
        = flags.has(sg::accel_build_flag::allow_update) || flags.has(sg::accel_build_flag::allow_compaction)
            ? _ctx.create_marked_structure_storage(result_size, storage)
            : _ctx.persistent.create_raw_buffer(result_size, sg::buffer_usage::accel_structure_storage, storage);
    auto const scratch_raw
        = _ctx.transient.create_raw_buffer(isize(prebuild.ScratchDataSizeInBytes), sg::buffer_usage::readwrite_buffer);
    auto const result = std::dynamic_pointer_cast<dx12_buffer const>(result_raw);
    auto const scratch = std::dynamic_pointer_cast<dx12_buffer const>(scratch_raw);
    CC_ASSERT(result != nullptr && scratch != nullptr, "acceleration-structure buffers are not dx12 buffers");

    // Order the build, all on the accel_build stage.
    // Only the AS *result* is an acceleration structure (accel_write).
    // Scratch is a plain UAV (shader_write / UNORDERED_ACCESS), and the geometry inputs are ordinary buffer reads (shader_read / SHADER_RESOURCE).
    // The AS access bits are illegal on non-AS buffers.
    // The tracker turns a prior upload of the inputs (copy_write) into the copy->read barrier.
    track_buffer_access(result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    track_buffer_access(scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    for (auto const& in : input_buffers)
        track_buffer_access(in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    flush_barriers();

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build_desc = {};
    build_desc.DestAccelerationStructureData = result->gpu_virtual_address();
    build_desc.ScratchAccelerationStructureData = scratch->gpu_virtual_address();
    build_desc.Inputs = inputs;
    {
        sg::impl::raytracing_driver_hold const driver_guard;
        list4->BuildRaytracingAccelerationStructure(&build_desc, 0, nullptr);
    }

    // A structure nothing may refit is written by this build alone, so its storage is frozen here, and every TLAS
    // built over it after this list is submitted reads it untracked.
    if (!flags.has(sg::accel_build_flag::allow_update))
        freeze(result);

    return std::make_shared<dx12_blas>(result, isize(prebuild.ResultDataMaxSizeInBytes),
                                       isize(prebuild.ScratchDataSizeInBytes),
                                       isize(prebuild.UpdateScratchDataSizeInBytes), flags, geometry_count);
}

sg::blas_handle dx12_command_list::raytracing_build_blas_triangles(cc::span<sg::blas_triangles const> geometries,
                                                                   sg::accel_build_flags flags,
                                                                   int /*hit_record_stride*/,
                                                                   sg::allocation_info const& storage)
{
    auto geometry = blas_geometry();
    describe_triangles(geometries, geometry);
    // a micromap is an input of the build like the geometry, which reads it as an acceleration structure
    for (auto const& micromap : geometry.micromaps)
        track_buffer_access(micromap, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    return build_blas_common(geometry.descs, geometry.inputs, flags, int(geometries.size()), storage);
}

sg::micromap_handle dx12_command_list::raytracing_build_micromap(sg::micromap_triangles const& triangles,
                                                                 sg::allocation_info const& storage)
{
#if SG_HAS_AGILITY
    CC_ASSERT(_ctx.supports(sg::feature::opacity_micromap), "opacity micromaps are not supported on this device");
    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    auto geometry = micromap_geometry();
    describe_micromap(triangles, geometry);
    auto const prebuild = prebuild_of(_ctx._device.Get(), geometry.inputs);
    CC_ASSERT(storage.is_dedicated() || storage.size_in_bytes >= isize(prebuild.ResultDataMaxSizeInBytes),
              "build_micromap: the storage placed for it holds less than micromap_build_sizes_for reports");

    auto const result_raw = _ctx.persistent.create_raw_buffer(isize(prebuild.ResultDataMaxSizeInBytes),
                                                              sg::buffer_usage::accel_structure_storage, storage);
    auto const scratch_raw
        = _ctx.transient.create_raw_buffer(isize(prebuild.ScratchDataSizeInBytes), sg::buffer_usage::readwrite_buffer);
    auto const result = std::dynamic_pointer_cast<dx12_buffer const>(result_raw);
    auto const scratch = std::dynamic_pointer_cast<dx12_buffer const>(scratch_raw);
    CC_ASSERT(result != nullptr && scratch != nullptr, "micromap buffers are not dx12 buffers");
    CC_ASSERT(result->gpu_virtual_address() % D3D12_RAYTRACING_OPACITY_MICROMAP_ARRAY_BYTE_ALIGNMENT == 0,
              "a micromap array starts 128-byte aligned");

    // ordered as a BLAS build is: the result is the structure, the rest are buffers the build reads or scratches
    track_buffer_access(result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    track_buffer_access(scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    track_buffer_access(geometry.states, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    track_buffer_access(geometry.descriptors, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    flush_barriers();

    auto const build_desc = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
        .DestAccelerationStructureData = result->gpu_virtual_address(),
        .Inputs = geometry.inputs,
        .ScratchAccelerationStructureData = scratch->gpu_virtual_address()};
    {
        sg::impl::raytracing_driver_hold const driver_guard;
        list4->BuildRaytracingAccelerationStructure(&build_desc, 0, nullptr);
    }
    return std::make_shared<dx12_micromap>(result, isize(prebuild.ResultDataMaxSizeInBytes),
                                           isize(prebuild.ScratchDataSizeInBytes), triangles.usage);
#else
    (void)triangles;
    (void)storage;
    CC_UNREACHABLE("micromaps are DXR 1.2's, which only the Agility SDK carries, and this build has none");
#endif
}

sg::micromap_build_sizes dx12_context::query_micromap_build_sizes(sg::micromap_triangles const& triangles) const
{
#if SG_HAS_AGILITY
    auto geometry = micromap_geometry();
    describe_micromap(triangles, geometry);
    auto const prebuild = prebuild_of(_device.Get(), geometry.inputs);
    return {.storage_in_bytes = isize(prebuild.ResultDataMaxSizeInBytes),
            .build_scratch_in_bytes = isize(prebuild.ScratchDataSizeInBytes)};
#else
    (void)triangles;
    CC_UNREACHABLE("micromaps are DXR 1.2's, which only the Agility SDK carries, and this build has none");
#endif
}

sg::blas_handle dx12_command_list::raytracing_build_blas_aabbs(cc::span<sg::blas_aabbs const> geometries,
                                                               sg::accel_build_flags flags,
                                                               int /*hit_record_stride*/,
                                                               sg::allocation_info const& storage)
{
    auto geometry = blas_geometry();
    describe_aabbs(geometries, geometry);
    return build_blas_common(geometry.descs, geometry.inputs, flags, int(geometries.size()), storage);
}

void dx12_command_list::refit_blas_common(sg::blas const& target,
                                          cc::span<D3D12_RAYTRACING_GEOMETRY_DESC const> geometry_descs,
                                          cc::span<dx12_buffer_handle const> input_buffers)
{
    CC_ASSERT(dynamic_cast<dx12_blas const*>(&target) != nullptr, "refit_blas: the BLAS is not a dx12 blas");
    auto const& storage = static_cast<dx12_blas const&>(target)._dx12_storage;

    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    // The flags must be the build's, and PERFORM_UPDATE reads the structure from its source, which is itself.
    auto inputs = blas_inputs_of(geometry_descs, target.build_flags());
    inputs.Flags |= D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
    auto const scratch_raw = _ctx.transient.create_raw_buffer(cc::max(target.update_scratch_size_in_bytes(), isize(1)),
                                                              sg::buffer_usage::readwrite_buffer);
    auto const scratch = std::dynamic_pointer_cast<dx12_buffer const>(scratch_raw);
    CC_ASSERT(scratch != nullptr, "acceleration-structure scratch is not a dx12 buffer");

    // The update reads and writes the structure, so it is ordered after every trace and build that read it before.
    track_buffer_access(storage, sg::pipeline_stage_flag::accel_build,
                        sg::access_flag::accel_read | sg::access_flag::accel_write);
    track_buffer_access(scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    for (auto const& in : input_buffers)
        track_buffer_access(in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    flush_barriers();

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build_desc = {};
    build_desc.DestAccelerationStructureData = storage->gpu_virtual_address();
    build_desc.SourceAccelerationStructureData = storage->gpu_virtual_address();
    build_desc.ScratchAccelerationStructureData = scratch->gpu_virtual_address();
    build_desc.Inputs = inputs;
    {
        // the Agility SDK's debug layer measures the update rightly, so nothing is hidden from it
        auto const layer_guard
            = compacted_refit_scope(static_cast<dx12_blas const&>(target)._is_compacted && !runs_agility_runtime());
        sg::impl::raytracing_driver_hold const driver_guard;
        list4->BuildRaytracingAccelerationStructure(&build_desc, 0, nullptr);
    }
}

sg::raw_buffer_handle dx12_command_list::raytracing_write_compacted_sizes(cc::span<sg::blas_handle const> built)
{
    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    // one D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE_DESC a structure, a u64 each, written as a UAV
    auto const sizes_raw = _ctx.transient.create_raw_buffer(
        built.size() * isize(sizeof(u64)), sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);
    auto const sizes = std::dynamic_pointer_cast<dx12_buffer const>(sizes_raw);
    CC_ASSERT(sizes != nullptr, "the compacted sizes' buffer is not a dx12 buffer");

    // the query reads the structures the builds just wrote, so it is ordered after all of them, by one flush
    auto sources = cc::vector<D3D12_GPU_VIRTUAL_ADDRESS>();
    sources.reserve(built.size());
    for (auto const& b : built)
    {
        CC_ASSERT(dynamic_cast<dx12_blas const*>(b.get()) != nullptr, "the BLAS is not a dx12 blas");
        auto const& structure = static_cast<dx12_blas const&>(*b)._dx12_storage;
        track_buffer_access(structure, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
        sources.push_back(structure->gpu_virtual_address());
    }
    track_buffer_access(sizes, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    flush_barriers();

    auto const desc = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC{
        .DestBuffer = sizes->gpu_virtual_address(),
        .InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE,
    };
    {
        sg::impl::raytracing_driver_hold const driver_guard;
        list4->EmitRaytracingAccelerationStructurePostbuildInfo(&desc, UINT(sources.size()), sources.data());
    }
    return sizes_raw;
}

sg::blas_handle dx12_command_list::raytracing_compact_blas(sg::blas const& source,
                                                           isize size_in_bytes,
                                                           sg::allocation_info const& storage)
{
    CC_ASSERT(dynamic_cast<dx12_blas const*>(&source) != nullptr, "compact_blas: the BLAS is not a dx12 blas");
    auto const& from = static_cast<dx12_blas const&>(source)._dx12_storage;

    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    // A copy that may still be refit is marked as a structure, as its build's storage was.
    auto const flags = source.build_flags();
    auto const result_raw
        = flags.has(sg::accel_build_flag::allow_update)
            ? _ctx.create_marked_structure_storage(size_in_bytes, storage)
            : _ctx.persistent.create_raw_buffer(size_in_bytes, sg::buffer_usage::accel_structure_storage, storage);
    auto const result = std::dynamic_pointer_cast<dx12_buffer const>(result_raw);
    CC_ASSERT(result != nullptr, "acceleration-structure storage is not a dx12 buffer");

    track_buffer_access(from, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    track_buffer_access(result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    flush_barriers();
    {
        sg::impl::raytracing_driver_hold const driver_guard;
        list4->CopyRaytracingAccelerationStructure(result->gpu_virtual_address(), from->gpu_virtual_address(),
                                                   D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
    }
    // Intel's dx12 driver orders the copy before what traces or refits it only through a legacy UAV barrier, never an
    // enhanced one: docs/bugs-external/intel-d3d12-enhanced-barrier-after-acceleration-structure-copy-ignored
    if (auto const& adapter = _ctx.metrics.adapter(); adapter.vendor_id == 0x8086 && !adapter.is_software)
    {
        auto const uav = D3D12_RESOURCE_BARRIER{
            .Type = D3D12_RESOURCE_BARRIER_TYPE_UAV,
            .UAV = {.pResource = result->_resource.Get()},
        };
        _list->ResourceBarrier(1, &uav);
    }
    if (!flags.has(sg::accel_build_flag::allow_update))
        freeze(result);

    return std::make_shared<dx12_blas>(result, size_in_bytes, source.build_scratch_size_in_bytes(),
                                       source.update_scratch_size_in_bytes(), flags, source.geometry_count(),
                                       /*is_compacted=*/true);
}

void dx12_command_list::raytracing_refit_blas_triangles(sg::blas const& target,
                                                        cc::span<sg::blas_triangles const> geometries)
{
    auto geometry = blas_geometry();
    describe_triangles(geometries, geometry);
    for (auto const& micromap : geometry.micromaps)
        track_buffer_access(micromap, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    refit_blas_common(target, geometry.descs, geometry.inputs);
}

void dx12_command_list::raytracing_refit_blas_aabbs(sg::blas const& target, cc::span<sg::blas_aabbs const> geometries)
{
    auto geometry = blas_geometry();
    describe_aabbs(geometries, geometry);
    refit_blas_common(target, geometry.descs, geometry.inputs);
}

sg::blas_build_sizes dx12_context::query_blas_build_sizes(cc::span<sg::blas_triangles const> geometries,
                                                          sg::accel_build_flags flags) const
{
    auto geometry = blas_geometry();
    describe_triangles(geometries, geometry);
    return sizes_of(prebuild_of(_device.Get(), blas_inputs_of(geometry.descs, flags)));
}

sg::blas_build_sizes dx12_context::query_blas_build_sizes(cc::span<sg::blas_aabbs const> geometries,
                                                          sg::accel_build_flags flags) const
{
    auto geometry = blas_geometry();
    describe_aabbs(geometries, geometry);
    return sizes_of(prebuild_of(_device.Get(), blas_inputs_of(geometry.descs, flags)));
}

sg::tlas_handle dx12_command_list::raytracing_build_tlas(cc::span<sg::tlas_instance const> instances,
                                                         sg::accel_build_flags flags,
                                                         sg::lifetime_scope scope)
{
    return build_tlas_of(instances, nullptr, flags, scope);
}

sg::tlas_handle dx12_command_list::raytracing_build_transient_tlas(cc::span<sg::tlas_instance_ref const> instances,
                                                                   sg::accel_build_flags flags)
{
    return build_tlas_of(instances, nullptr, flags, sg::lifetime_scope::transient);
}

sg::tlas_handle dx12_command_list::raytracing_build_written_tlas(cc::span<sg::tlas_instance const> instances,
                                                                 sg::gpu_tlas_instances const& written,
                                                                 sg::accel_build_flags flags,
                                                                 sg::lifetime_scope scope)
{
    return build_tlas_of(instances, &written, flags, scope);
}

sg::tlas_handle dx12_command_list::raytracing_build_written_transient_tlas(cc::span<sg::tlas_instance_ref const> instances,
                                                                           sg::gpu_tlas_instances const& written,
                                                                           sg::accel_build_flags flags)
{
    return build_tlas_of(instances, &written, flags, sg::lifetime_scope::transient);
}

// SGL's `accel.tlas_instance` is this record, as Vulkan's VkAccelerationStructureInstanceKHR is.
static_assert(sizeof(sg::gpu_tlas_instance) == sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
#if SG_HAS_AGILITY
static_assert(D3D12_RAYTRACING_INSTANCE_FLAG_DISABLE_OMMS == 0x20, "accel.disable_micromaps names this flag");
#endif

template <class Instance>
sg::tlas_handle dx12_command_list::build_tlas_of(cc::span<Instance const> instances,
                                                 sg::gpu_tlas_instances const* written,
                                                 sg::accel_build_flags flags,
                                                 sg::lifetime_scope scope)
{
    CC_ASSERT(_ctx.supports_raytracing(), "ray tracing is not supported on this device (check "
                                          "cmd.raytracing.is_supported())");
    auto const written_count = written == nullptr ? isize(0) : isize(written->count);
    CC_ASSERT(!instances.empty() || written_count > 0, "build_tlas needs at least one instance");
    auto const instance_count = instances.size() + written_count;

    // QueryInterface OUTSIDE the assert — the out-param is a side effect (see build_blas_common).
    ComPtr<ID3D12Device5> device5;
    [[maybe_unused]] HRESULT const device5_hr = _ctx._device.As(&device5);
    CC_ASSERT(SUCCEEDED(device5_hr) && device5, "ID3D12Device5 unavailable (SDK/driver too old for DXR)");
    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    // Pack the instances into DXR descs, collecting the referenced BLASes: held ones to keep alive, and the storage of
    // those not frozen to barrier accel_read.
    // Each BLAS is collected once however many instances name it, and nothing per instance touches a reference count.
    // A borrowed BLAS is not kept: the TLAS is transient, and a BLAS dropped in its epoch is released once that retires.
    constexpr auto holds = std::is_same_v<Instance, sg::tlas_instance>;
    cc::vector<D3D12_RAYTRACING_INSTANCE_DESC> instance_descs;
    instance_descs.reserve(instances.size());
    cc::vector<sg::blas_handle> referenced_blases;
    cc::vector<dx12_buffer_handle> referenced_storage;
    auto const build = sg::impl::next_tlas_build();

    for (auto const& inst : instances)
    {
        auto const* const blas = sg::impl::blas_of(inst);
        CC_ASSERT(blas != nullptr, "tlas_instance.blas is null");
        CC_ASSERT(!blas->is_expired(), "tlas_instance.blas is expired");
        CC_ASSERT(inst.instance_id < (1u << 24), "tlas_instance.instance_id must fit in 24 bits");
        CC_ASSERT(inst.hit_group_offset < (1u << 24), "tlas_instance.hit_group_offset must fit in 24 bits");
        auto const* const dx_blas = static_cast<dx12_blas const*>(blas);
        if (sg::impl::first_take(*blas, build))
        {
            CC_ASSERT(dynamic_cast<dx12_blas const*>(blas) != nullptr, "tlas_instance.blas is not a dx12 blas");
            if constexpr (holds)
                referenced_blases.push_back(inst.blas);
            if (!dx_blas->_dx12_storage->is_frozen())
                referenced_storage.push_back(dx_blas->_dx12_storage);
        }

        D3D12_RAYTRACING_INSTANCE_DESC d = {};
        for (int k = 0; k < 12; ++k) // both row-major 3x4: element k maps straight through
            (&d.Transform[0][0])[k] = inst.transform[k];
        d.InstanceID = inst.instance_id;
        d.InstanceMask = inst.mask;
        d.InstanceContributionToHitGroupIndex = inst.hit_group_offset;

        D3D12_RAYTRACING_INSTANCE_FLAGS iflags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
        switch (inst.cull_mode)
        {
        case sg::instance_cull_mode::back:
            break; // default winding, no flag
        case sg::instance_cull_mode::front:
            iflags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_FRONT_COUNTERCLOCKWISE;
            break;
        case sg::instance_cull_mode::none:
            iflags |= D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE;
            break;
        }
        if (inst.opaque_override.has_value())
            iflags |= inst.opaque_override.value() ? D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_OPAQUE
                                                   : D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE;
#if SG_HAS_AGILITY
        if (!inst.uses_micromaps)
            iflags |= D3D12_RAYTRACING_INSTANCE_FLAG_DISABLE_OMMS;
#endif
        d.Flags = UINT(iflags);
        d.AccelerationStructure = dx_blas->_address;

        instance_descs.push_back(d);
    }

    // The written records may name any BLAS of their tables, each held and read as a host instance's is.
    if (written != nullptr)
        for (auto const& table : written->tables)
            for (auto const& blas : table->blases())
                if (sg::impl::first_take(*blas, build))
                {
                    auto const* const dx_blas = dynamic_cast<dx12_blas const*>(blas.get());
                    CC_ASSERT(dx_blas != nullptr, "a table's blas is not a dx12 blas");
                    referenced_blases.push_back(blas);
                    if (!dx_blas->_dx12_storage->is_frozen())
                        referenced_storage.push_back(dx_blas->_dx12_storage);
                }

    // Upload the packed descs into a transient build-input buffer (copy_dst so the inline upload can write it), and
    // copy the written records after them.
    auto const desc_size = isize(sizeof(D3D12_RAYTRACING_INSTANCE_DESC));
    auto const instance_raw = _ctx.transient.create_raw_buffer(
        instance_count * desc_size, sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto const instance_buf = std::dynamic_pointer_cast<dx12_buffer const>(instance_raw);
    CC_ASSERT(instance_buf != nullptr, "instance buffer is not a dx12 buffer");

    if (!instance_descs.empty())
    {
        track_buffer_access(instance_buf, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
        flush_barriers();
        _ctx._upload_inline.upload_buffer(
            *this, *instance_buf, cc::as_bytes(cc::span<D3D12_RAYTRACING_INSTANCE_DESC const>(instance_descs)), 0);
    }
    if (written_count > 0)
    {
        copy_buffer_region(written->records, instance_raw, written->offset_in_bytes, instances.size() * desc_size,
                           written_count * desc_size);
        keep_bound(written->records);
    }

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS inputs = {};
    inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
    inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
    inputs.Flags = to_dxr_build_flags(flags);
    inputs.NumDescs = UINT(instance_count);
    inputs.InstanceDescs = instance_buf->gpu_virtual_address();

    D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO prebuild = {};
    {
        // A ray-tracing driver call; see shaped-graphics/context/impl/device_lifecycle.hh.
        sg::impl::raytracing_driver_hold const driver_guard;
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&inputs, &prebuild);
    }
    CC_ASSERT(prebuild.ResultDataMaxSizeInBytes > 0, "prebuild reported a zero-size TLAS result");

    // A transient structure's storage is placed in this epoch's transient heap, which the next epoch reuses.
    auto const result_raw = scope == sg::lifetime_scope::transient
                              ? _ctx.transient.create_raw_buffer(isize(prebuild.ResultDataMaxSizeInBytes),
                                                                 sg::buffer_usage::accel_structure_storage)
                              : _ctx.persistent.create_raw_buffer(isize(prebuild.ResultDataMaxSizeInBytes),
                                                                  sg::buffer_usage::accel_structure_storage);
    auto const scratch_raw
        = _ctx.transient.create_raw_buffer(isize(prebuild.ScratchDataSizeInBytes), sg::buffer_usage::readwrite_buffer);
    auto const result = std::dynamic_pointer_cast<dx12_buffer const>(result_raw);
    auto const scratch = std::dynamic_pointer_cast<dx12_buffer const>(scratch_raw);
    CC_ASSERT(result != nullptr && scratch != nullptr, "acceleration-structure buffers are not dx12 buffers");

    // The top-level build writes the result (accel_write) and uses scratch as a UAV (shader_write).
    // The instance descs are an ordinary buffer read (shader_read) — they are not an acceleration structure.
    // Each referenced BLAS is read *as* an acceleration structure (accel_read).
    track_buffer_access(result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    track_buffer_access(scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    track_buffer_access(instance_buf, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    for (auto const& s : referenced_storage)
        track_buffer_access(s, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    flush_barriers();

    D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build_desc = {};
    build_desc.DestAccelerationStructureData = result->gpu_virtual_address();
    build_desc.ScratchAccelerationStructureData = scratch->gpu_virtual_address();
    build_desc.Inputs = inputs;
    {
        sg::impl::raytracing_driver_hold const driver_guard;
        list4->BuildRaytracingAccelerationStructure(&build_desc, 0, nullptr);
    }

    auto tlas = std::make_shared<dx12_tlas>(
        result, isize(prebuild.ResultDataMaxSizeInBytes), isize(prebuild.ScratchDataSizeInBytes),
        isize(prebuild.UpdateScratchDataSizeInBytes), flags, int(instance_count), cc::move(referenced_blases));
    if (scope == sg::lifetime_scope::transient)
    {
        sg::impl::set_scope(*tlas, scope);
        _ctx._transient_expiring_tlases.lock([&](cc::vector<std::weak_ptr<sg::tlas const>>& v) { v.push_back(tlas); });
    }
    return tlas;
}
} // namespace sg::backend::dx12

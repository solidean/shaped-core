// vulkan_raytracing: acceleration-structure builds (cmd.raytracing).
// Translates the backend-neutral geometry / instance inputs into VkAccelerationStructureGeometryKHR, sizes the result
// from vkGetAccelerationStructureBuildSizesKHR, and records the build.
// See libs/graphics/shaped-graphics/docs/concepts/acceleration-structures.md.
//
// The barrier policy is sg's rather than either API's, and carries over unchanged from dx12: only the *result* is an
// acceleration structure (accel_write), scratch is a plain storage buffer (shader_write), the geometry inputs are
// ordinary reads (shader_read), and a referenced BLAS is read as a structure (accel_read).
//
// Where Vulkan is simpler: a built structure is not pinned to a permanent state.
// D3D12 forbids transitioning an acceleration-structure resource at all, so dx12 has to keep those buffers out of the
// ordinary barrier path; Vulkan uses the same barriers as everything else.

#include <clean-core/common/assert.hh>
#include <clean-core/common/assertf.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <shaped-graphics/backends/vulkan/vulkan_acceleration_structure.hh>
#include <shaped-graphics/backends/vulkan/vulkan_binding_group.hh>
#include <shaped-graphics/backends/vulkan/vulkan_command_list.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raytracing_pipeline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raytracing_shader_table.hh>
#include <shaped-graphics/backends/vulkan/vulkan_texture.hh>
#include <shaped-graphics/barrier/access_inference.hh>
#include <shaped-graphics/raytracing/blas_table.hh>

#include <type_traits>

namespace sg::backend::vulkan
{
namespace
{
[[nodiscard]] VkBuildAccelerationStructureFlagsKHR to_vk_build_flags(sg::accel_build_flags f)
{
    CC_ASSERT(!f.has_all(sg::accel_build_flag::fast_trace | sg::accel_build_flag::fast_build),
              "fast_trace and fast_build are mutually exclusive");
    VkBuildAccelerationStructureFlagsKHR out = 0;
    if (f.has(sg::accel_build_flag::fast_trace))
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    if (f.has(sg::accel_build_flag::fast_build))
        out |= VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    if (f.has(sg::accel_build_flag::allow_update))
        out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_UPDATE_BIT_KHR;
    if (f.has(sg::accel_build_flag::allow_compaction))
        out |= VK_BUILD_ACCELERATION_STRUCTURE_ALLOW_COMPACTION_BIT_KHR;
    if (f.has(sg::accel_build_flag::minimize_memory))
        out |= VK_BUILD_ACCELERATION_STRUCTURE_LOW_MEMORY_BIT_KHR;
    return out;
}

/// Downcast + validate a build-input buffer, asserting the common misuses.
[[nodiscard]] vulkan_buffer_handle require_build_input(sg::raw_buffer_handle const& buffer)
{
    CC_ASSERT(buffer != nullptr, "acceleration-structure build input buffer is null");
    auto const b = std::dynamic_pointer_cast<vulkan_buffer const>(buffer);
    CC_ASSERT(b != nullptr, "build input buffer is not a vulkan buffer");
    CC_ASSERT(!b->is_expired(), "build input buffer is a transient buffer used past its epoch (expired)");
    CC_ASSERT(b->usage().has(sg::buffer_usage::accel_structure_build_input),
              "acceleration-structure build input buffer must have buffer_usage::accel_structure_build_input");
    return b;
}

/// A BLAS's Vulkan geometry: its descs, primitive counts and ranges, the buffers its build reads, and the micromaps it reads.
/// A geometry's micromap rides its triangles' pNext, so the links and their usage counts are reserved up front and never move.
struct blas_geometry
{
    cc::vector<VkAccelerationStructureGeometryKHR> descs;
    cc::vector<u32> primitive_counts;
    cc::vector<VkAccelerationStructureBuildRangeInfoKHR> ranges;
    cc::vector<vulkan_buffer_handle> inputs;
    cc::vector<vulkan_buffer_handle> micromap_storage;
    cc::vector<VkAccelerationStructureTrianglesOpacityMicromapEXT> micromap_links;
    cc::vector<cc::vector<VkMicromapUsageEXT>> micromap_link_usage;
};

/// `geometries` as Vulkan descs into `out`, which the build and the size query share: the sizes are the build's because the descs are.
void describe_triangles(cc::span<sg::blas_triangles const> geometries, blas_geometry& out)
{
    out.micromap_links.reserve(geometries.size());
    out.micromap_link_usage.reserve(geometries.size());
    for (auto const& g : geometries)
    {
        CC_ASSERT(g.vertex_count > 0, "triangle geometry needs a positive vertex_count");
        CC_ASSERT(g.vertex_stride_in_bytes > 0, "triangle geometry needs a positive vertex_stride_in_bytes");
        auto const verts = require_build_input(g.vertices);
        out.inputs.push_back(verts);

        auto triangles = VkAccelerationStructureGeometryTrianglesDataKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
            .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
            .vertexData = {.deviceAddress = verts->_device_address + VkDeviceAddress(g.vertex_offset_in_bytes)},
            .vertexStride = VkDeviceSize(g.vertex_stride_in_bytes),
            // maxVertex is the highest index the build may read, so it is one less than the count.
            .maxVertex = u32(g.vertex_count - 1),
            .indexType = VK_INDEX_TYPE_NONE_KHR,
        };

        u32 primitives = 0;
        if (g.indices != nullptr)
        {
            CC_ASSERT(g.index_count > 0 && g.index_count % 3 == 0, "indexed triangles need index_count > 0 and a "
                                                                   "multiple of 3");
            auto const idx = require_build_input(g.indices);
            out.inputs.push_back(idx);
            triangles.indexType = g.index_type == sg::index_format::uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32;
            triangles.indexData.deviceAddress = idx->_device_address + VkDeviceAddress(g.index_offset_in_bytes);
            primitives = u32(g.index_count / 3);
        }
        else
        {
            CC_ASSERT(g.vertex_count % 3 == 0, "non-indexed triangles need vertex_count to be a multiple of 3");
            primitives = u32(g.vertex_count / 3);
        }

        if (g.transform != nullptr)
        {
            auto const tf = require_build_input(g.transform);
            out.inputs.push_back(tf);
            triangles.transformData.deviceAddress = tf->_device_address + VkDeviceAddress(g.transform_offset_in_bytes);
        }

        if (g.micromap != nullptr)
        {
            auto const* const mm = dynamic_cast<vulkan_micromap const*>(g.micromap.get());
            CC_ASSERT(mm != nullptr, "blas_triangles.micromap is not a vulkan micromap");
            auto const indices = require_build_input(g.micromap_indices);
            out.inputs.push_back(indices);
            out.micromap_storage.push_back(mm->_vulkan_storage);

            auto usage = cc::vector<VkMicromapUsageEXT>();
            auto const counts = g.micromap_usage_counts.empty()
                                  ? g.micromap->usage()
                                  : cc::span<sg::micromap_usage const>(g.micromap_usage_counts);
            for (auto const& u : counts)
                usage.push_back({.count = u.count, .subdivisionLevel = u.subdivision_level, .format = u32(u.format)});
            out.micromap_link_usage.push_back(cc::move(usage));

            auto const wide = g.micromap_index_type == sg::index_format::uint32;
            out.micromap_links.push_back(VkAccelerationStructureTrianglesOpacityMicromapEXT{
                .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_TRIANGLES_OPACITY_MICROMAP_EXT,
                .indexType = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16,
                .indexBuffer
                = {.deviceAddress = indices->_device_address + VkDeviceAddress(g.micromap_indices_offset_in_bytes)},
                .indexStride = VkDeviceSize(wide ? 4 : 2),
                .usageCountsCount = u32(out.micromap_link_usage.back().size()),
                .pUsageCounts = out.micromap_link_usage.back().data(),
                .micromap = mm->_micromap,
            });
            triangles.pNext = &out.micromap_links.back();
        }

        out.descs.push_back(VkAccelerationStructureGeometryKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
            .geometry = {.triangles = triangles},
            .flags = g.is_opaque ? VkGeometryFlagsKHR(VK_GEOMETRY_OPAQUE_BIT_KHR) : VkGeometryFlagsKHR(0),
        });
        out.primitive_counts.push_back(primitives);
        out.ranges.push_back({.primitiveCount = primitives});
    }
}

/// `geometries` as Vulkan descs into `out`, as describe_triangles does.
void describe_aabbs(cc::span<sg::blas_aabbs const> geometries, blas_geometry& out)
{
    for (auto const& g : geometries)
    {
        CC_ASSERT(g.aabb_count > 0, "procedural geometry needs a positive aabb_count");
        CC_ASSERT(g.aabb_stride_in_bytes > 0 && g.aabb_stride_in_bytes % 8 == 0, "aabb_stride_in_bytes must be "
                                                                                 "positive and a multiple of 8");
        auto const aabbs = require_build_input(g.aabbs);
        out.inputs.push_back(aabbs);

        out.descs.push_back(VkAccelerationStructureGeometryKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_AABBS_KHR,
            .geometry
            = {.aabbs = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR,
                         .data = {.deviceAddress = aabbs->_device_address + VkDeviceAddress(g.aabb_offset_in_bytes)},
                         .stride = VkDeviceSize(g.aabb_stride_in_bytes)}},
            .flags = g.is_opaque ? VkGeometryFlagsKHR(VK_GEOMETRY_OPAQUE_BIT_KHR) : VkGeometryFlagsKHR(0),
        });
        out.primitive_counts.push_back(u32(g.aabb_count));
        out.ranges.push_back({.primitiveCount = u32(g.aabb_count)});
    }
}

/// A micromap's Vulkan build info, which the build and the size query share: the info points at the usage counts,
/// so it is filled in place and never moved; and the buffers the build reads.
struct micromap_geometry
{
    cc::vector<VkMicromapUsageEXT> usage;
    VkMicromapBuildInfoEXT info = {};
    vulkan_buffer_handle states;
    vulkan_buffer_handle descriptors;
};

void describe_micromap(VkPhysicalDeviceOpacityMicromapPropertiesEXT const& props,
                       sg::micromap_triangles const& triangles,
                       micromap_geometry& out)
{
    for (auto const& u : triangles.usage)
    {
        auto const max_level = u.format == sg::micromap_format::four_state ? props.maxOpacity4StateSubdivisionLevel
                                                                           : props.maxOpacity2StateSubdivisionLevel;
        CC_ASSERTF(u.subdivision_level <= max_level, "micromap subdivision level {} exceeds the device's limit of {}",
                   u.subdivision_level, max_level);
        out.usage.push_back({.count = u.count, .subdivisionLevel = u.subdivision_level, .format = u32(u.format)});
    }
    out.states = require_build_input(triangles.states);
    out.descriptors = require_build_input(triangles.descriptors);
    auto const states_address = out.states->_device_address + VkDeviceAddress(triangles.states_offset_in_bytes);
    auto const descriptors_address
        = out.descriptors->_device_address + VkDeviceAddress(triangles.descriptors_offset_in_bytes);
    CC_ASSERT(states_address % 256 == 0, "micromap states must start 256-byte aligned");
    CC_ASSERT(descriptors_address % 256 == 0, "micromap descriptors must start 256-byte aligned");
    out.info = VkMicromapBuildInfoEXT{
        .sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_INFO_EXT,
        .type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT,
        .flags = VK_BUILD_MICROMAP_PREFER_FAST_TRACE_BIT_EXT,
        .mode = VK_BUILD_MICROMAP_MODE_BUILD_EXT,
        .usageCountsCount = u32(out.usage.size()),
        .pUsageCounts = out.usage.data(),
        .data = {.deviceAddress = states_address},
        .triangleArray = {.deviceAddress = descriptors_address},
        .triangleArrayStride = VkDeviceSize(sizeof(sg::micromap_descriptor)),
    };
}
} // namespace

vulkan_blas::~vulkan_blas()
{
    hand_finalizers_to_storage();
    if (_accel == VK_NULL_HANDLE)
        return;

    vulkan_expiring_resource expiring;
    auto* const ctx = &_ctx;
    expiring.finalizers.push_back(
        [ctx, accel = _accel]
        { ctx->_raytracing_functions.destroy_acceleration_structure(ctx->_device, accel, nullptr); });
    _ctx.schedule_deferred_deletion(cc::move(expiring));
}

vulkan_micromap::~vulkan_micromap()
{
    hand_finalizers_to_storage();
    if (_micromap == VK_NULL_HANDLE)
        return;

    vulkan_expiring_resource expiring;
    auto* const ctx = &_ctx;
    expiring.finalizers.push_back([ctx, micromap = _micromap]
                                  { ctx->_raytracing_functions.destroy_micromap(ctx->_device, micromap, nullptr); });
    _ctx.schedule_deferred_deletion(cc::move(expiring));
}

vulkan_tlas::~vulkan_tlas()
{
    if (_accel == VK_NULL_HANDLE)
        return;

    vulkan_expiring_resource expiring;
    auto* const ctx = &_ctx;
    expiring.finalizers.push_back(
        [ctx, accel = _accel]
        { ctx->_raytracing_functions.destroy_acceleration_structure(ctx->_device, accel, nullptr); });
    _ctx.schedule_deferred_deletion(cc::move(expiring));
}

/// The three things every build needs once its geometry is described: the sizes, the result storage with its
/// structure object, and the scratch.
/// Shared by the BLAS and TLAS paths, which differ only in their geometry and their type.
vulkan_command_list::built_acceleration_structure vulkan_command_list::build_acceleration_structure(
    VkAccelerationStructureTypeKHR type,
    cc::span<VkAccelerationStructureGeometryKHR const> geometries,
    cc::span<u32 const> primitive_counts,
    cc::span<VkAccelerationStructureBuildRangeInfoKHR const> ranges,
    sg::accel_build_flags flags,
    sg::lifetime_scope result_scope,
    sg::allocation_info const& storage)
{
    auto const& rt = _ctx._raytracing_functions;

    auto geometry_info = VkAccelerationStructureBuildGeometryInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = type,
        .flags = to_vk_build_flags(flags),
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = u32(geometries.size()),
        .pGeometries = geometries.data(),
    };

    auto sizes = VkAccelerationStructureBuildSizesInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    rt.get_build_sizes(_ctx._device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &geometry_info,
                       primitive_counts.data(), &sizes);
    CC_ASSERT(sizes.accelerationStructureSize > 0, "the build-size query reported a zero-size result");

    // Persistent result (valid across epochs) + transient scratch (recycled once its epoch retires) — sg's policy,
    // and the same split dx12 makes.
    //
    // The scratch is over-allocated by the device's scratch alignment so its *offset* can be aligned up: sg's
    // allocator has no alignment argument, and a misaligned scratch address is a hard validation error rather than a
    // slow path.
    auto const scratch_alignment
        = isize(_ctx.acceleration_structure_properties().minAccelerationStructureScratchOffsetAlignment);
    // A transient result, which a TLAS rebuilt every frame asks for, lives in this epoch's transient storage;
    // a persistent one where `storage` places it.
    CC_ASSERT(storage.is_dedicated() || result_scope == sg::lifetime_scope::persistent,
              "only a persistent structure takes storage of the caller's");
    CC_ASSERT(storage.is_dedicated() || storage.size_in_bytes >= isize(sizes.accelerationStructureSize),
              "build_blas: the storage placed for it holds less than blas_build_sizes_for reports");
    auto const result_raw = result_scope == sg::lifetime_scope::transient
                              ? _ctx.transient.create_raw_buffer(isize(sizes.accelerationStructureSize),
                                                                 sg::buffer_usage::accel_structure_storage)
                              : _ctx.persistent.create_raw_buffer(isize(sizes.accelerationStructureSize),
                                                                  sg::buffer_usage::accel_structure_storage, storage);
    auto const scratch_raw = _ctx.transient.create_raw_buffer(isize(sizes.buildScratchSize) + scratch_alignment,
                                                              sg::buffer_usage::readwrite_buffer);
    auto const result = std::dynamic_pointer_cast<vulkan_buffer const>(result_raw);
    auto const scratch = std::dynamic_pointer_cast<vulkan_buffer const>(scratch_raw);
    CC_ASSERT(result != nullptr && scratch != nullptr, "acceleration-structure buffers are not vulkan buffers");

    // The structure object over the result buffer.
    // This is what dx12 has no counterpart for: there, the buffer's address *is* the structure.
    auto const create_info = VkAccelerationStructureCreateInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = result->_buffer,
        .offset = 0,
        .size = sizes.accelerationStructureSize,
        .type = type,
    };
    VkAccelerationStructureKHR accel = VK_NULL_HANDLE;
    VkResult const r = rt.create_acceleration_structure(_ctx._device, &create_info, nullptr, &accel);
    CC_ASSERT(r == VK_SUCCESS, "vkCreateAccelerationStructureKHR failed");

    auto const address_info = VkAccelerationStructureDeviceAddressInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
        .accelerationStructure = accel,
    };
    VkDeviceAddress const address = rt.get_device_address(_ctx._device, &address_info);

    // The scratch address, rounded up to the device's required alignment.
    VkDeviceAddress scratch_address = scratch->_device_address;
    if (scratch_alignment > 1)
    {
        auto const mask = VkDeviceAddress(scratch_alignment) - 1;
        scratch_address = (scratch_address + mask) & ~mask;
    }

    geometry_info.dstAccelerationStructure = accel;
    geometry_info.scratchData.deviceAddress = scratch_address;

    // Order the build.
    // Every access is on the accel_build stage.
    track_buffer_access(*result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    track_buffer_access(*scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    return {.info = geometry_info,
            .result = result,
            .accel = accel,
            .address = address,
            .size_in_bytes = isize(sizes.accelerationStructureSize),
            .build_scratch_size_in_bytes = isize(sizes.buildScratchSize),
            .update_scratch_size_in_bytes = isize(sizes.updateScratchSize),
            .ranges = cc::vector<VkAccelerationStructureBuildRangeInfoKHR>::create_copy_of(ranges)};
}

sg::blas_handle vulkan_command_list::raytracing_build_blas_triangles(cc::span<sg::blas_triangles const> geometries,
                                                                     sg::accel_build_flags flags,
                                                                     int /*hit_record_stride*/,
                                                                     sg::allocation_info const& storage)
{
    CC_ASSERT(_ctx.is_raytracing_supported(), "ray tracing is not supported on this device (check "
                                              "cmd.raytracing.is_supported())");
    CC_ASSERT(!geometries.empty(), "build_blas needs at least one geometry");

    auto geometry = blas_geometry();
    describe_triangles(geometries, geometry);
    auto built = build_acceleration_structure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, geometry.descs,
                                              geometry.primitive_counts, geometry.ranges, flags,
                                              sg::lifetime_scope::persistent, storage);
    for (auto const& in : geometry.inputs)
        track_buffer_access(*in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    for (auto const& micromap : geometry.micromap_storage)
        track_buffer_access(*micromap, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    record_acceleration_structure_build(built);

    // A structure nothing may refit is written by this build alone; see dx12_command_list::build_blas_common.
    if (!flags.has(sg::accel_build_flag::allow_update))
        freeze(built.result);

    return std::make_shared<vulkan_blas>(_ctx, built.result, built.accel, built.address, built.size_in_bytes,
                                         built.build_scratch_size_in_bytes, built.update_scratch_size_in_bytes, flags,
                                         int(geometries.size()));
}

sg::raw_buffer_handle vulkan_command_list::raytracing_write_compacted_sizes(cc::span<sg::blas_handle const> built)
{
    auto const& rt = _ctx._raytracing_functions;

    // Vulkan reports a compacted size through a query alone, so a pool of one query each, released once this epoch retires.
    auto const pool_info = VkQueryPoolCreateInfo{
        .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        .queryType = VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR,
        .queryCount = u32(built.size()),
    };
    VkQueryPool pool = VK_NULL_HANDLE;
    [[maybe_unused]] VkResult const r = vkCreateQueryPool(_ctx._device, &pool_info, nullptr, &pool);
    CC_ASSERT(r == VK_SUCCESS, "vkCreateQueryPool failed");
    auto expiring = vulkan_expiring_resource();
    expiring.finalizers.push_back([device = _ctx._device, pool] { vkDestroyQueryPool(device, pool, nullptr); });
    _ctx.schedule_deferred_deletion(cc::move(expiring));

    auto const sizes_raw = _ctx.transient.create_raw_buffer(built.size() * isize(sizeof(u64)),
                                                            sg::buffer_usage::copy_src | sg::buffer_usage::copy_dst);
    auto const sizes = std::dynamic_pointer_cast<vulkan_buffer const>(sizes_raw);
    CC_ASSERT(sizes != nullptr, "the compacted sizes' buffer is not a vulkan buffer");

    // the queries read the structures the builds just wrote, so they are ordered after all of them, by one flush
    auto accels = cc::vector<VkAccelerationStructureKHR>();
    accels.reserve(built.size());
    for (auto const& b : built)
    {
        CC_ASSERT(dynamic_cast<vulkan_blas const*>(b.get()) != nullptr, "the BLAS is not a vulkan blas");
        auto const& blas = static_cast<vulkan_blas const&>(*b);
        track_buffer_access(*blas._vulkan_storage, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
        accels.push_back(blas._accel);
    }
    track_buffer_access(*sizes, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();
    vkCmdResetQueryPool(_buffer, pool, 0, u32(accels.size()));
    rt.cmd_write_properties(_buffer, u32(accels.size()), accels.data(),
                            VK_QUERY_TYPE_ACCELERATION_STRUCTURE_COMPACTED_SIZE_KHR, pool, 0);
    vkCmdCopyQueryPoolResults(_buffer, pool, 0, u32(accels.size()), sizes->_buffer, 0, VkDeviceSize(sizeof(u64)),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);

    // every stage before the readback, as finalize_queries_before_close orders its copy for AMD's driver
    auto const after_query_copy = VkMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
    };
    auto const dependency = VkDependencyInfo{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .memoryBarrierCount = 1,
        .pMemoryBarriers = &after_query_copy,
    };
    vkCmdPipelineBarrier2(_buffer, &dependency);
    return sizes_raw;
}

sg::blas_handle vulkan_command_list::raytracing_compact_blas(sg::blas const& source,
                                                             isize size_in_bytes,
                                                             sg::allocation_info const& storage)
{
    CC_ASSERT(dynamic_cast<vulkan_blas const*>(&source) != nullptr, "compact_blas: the BLAS is not a vulkan blas");
    auto const& from = static_cast<vulkan_blas const&>(source);
    auto const& rt = _ctx._raytracing_functions;

    auto const result_raw
        = _ctx.persistent.create_raw_buffer(size_in_bytes, sg::buffer_usage::accel_structure_storage, storage);
    auto const result = std::dynamic_pointer_cast<vulkan_buffer const>(result_raw);
    CC_ASSERT(result != nullptr, "acceleration-structure storage is not a vulkan buffer");
    auto const create_info = VkAccelerationStructureCreateInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = result->_buffer,
        .offset = 0,
        .size = VkDeviceSize(size_in_bytes),
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
    };
    VkAccelerationStructureKHR accel = VK_NULL_HANDLE;
    [[maybe_unused]] VkResult const r = rt.create_acceleration_structure(_ctx._device, &create_info, nullptr, &accel);
    CC_ASSERT(r == VK_SUCCESS, "vkCreateAccelerationStructureKHR failed");
    auto const address_info = VkAccelerationStructureDeviceAddressInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
        .accelerationStructure = accel,
    };
    VkDeviceAddress const address = rt.get_device_address(_ctx._device, &address_info);

    track_buffer_access(*from._vulkan_storage, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    track_buffer_access(*result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    flush_barriers();
    auto const copy_info = VkCopyAccelerationStructureInfoKHR{
        .sType = VK_STRUCTURE_TYPE_COPY_ACCELERATION_STRUCTURE_INFO_KHR,
        .src = from._accel,
        .dst = accel,
        .mode = VK_COPY_ACCELERATION_STRUCTURE_MODE_COMPACT_KHR,
    };
    rt.cmd_copy_acceleration_structure(_buffer, &copy_info);

    auto const flags = source.build_flags();
    if (!flags.has(sg::accel_build_flag::allow_update))
        freeze(result_raw);
    return std::make_shared<vulkan_blas>(_ctx, result, accel, address, size_in_bytes,
                                         source.build_scratch_size_in_bytes(), source.update_scratch_size_in_bytes(),
                                         flags, source.geometry_count());
}

sg::micromap_handle vulkan_command_list::raytracing_build_micromap(sg::micromap_triangles const& triangles,
                                                                   sg::allocation_info const& storage)
{
    CC_ASSERT(_ctx.is_opacity_micromap_supported(), "opacity micromaps are not supported on this device");
    auto const& rt = _ctx._raytracing_functions;

    auto geometry = micromap_geometry();
    describe_micromap(_ctx.opacity_micromap_properties(), triangles, geometry);
    auto& info = geometry.info;
    auto const& states = geometry.states;
    auto const& descriptors = geometry.descriptors;
    auto sizes = VkMicromapBuildSizesInfoEXT{.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
    rt.get_micromap_build_sizes(_ctx._device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &sizes);
    CC_ASSERT(sizes.micromapSize > 0, "the micromap build-size query reported a zero-size result");
    CC_ASSERT(storage.is_dedicated() || storage.size_in_bytes >= isize(sizes.micromapSize),
              "build_micromap: the storage placed for it holds less than micromap_build_sizes_for reports");

    // The same split as an acceleration structure: a persistent result where `storage` places it, and a transient scratch, aligned up by hand.
    auto const scratch_alignment = cc::max(
        isize(256), isize(_ctx.acceleration_structure_properties().minAccelerationStructureScratchOffsetAlignment));
    auto const result_raw = _ctx.persistent.create_raw_buffer(isize(sizes.micromapSize),
                                                              sg::buffer_usage::accel_structure_storage, storage);
    auto const scratch_raw = _ctx.transient.create_raw_buffer(isize(sizes.buildScratchSize) + scratch_alignment,
                                                              sg::buffer_usage::readwrite_buffer);
    auto const result = std::dynamic_pointer_cast<vulkan_buffer const>(result_raw);
    auto const scratch = std::dynamic_pointer_cast<vulkan_buffer const>(scratch_raw);
    CC_ASSERT(result != nullptr && scratch != nullptr, "micromap buffers are not vulkan buffers");

    auto const create_info = VkMicromapCreateInfoEXT{
        .sType = VK_STRUCTURE_TYPE_MICROMAP_CREATE_INFO_EXT,
        .buffer = result->_buffer,
        .offset = 0,
        .size = sizes.micromapSize,
        .type = VK_MICROMAP_TYPE_OPACITY_MICROMAP_EXT,
    };
    VkMicromapEXT micromap = VK_NULL_HANDLE;
    VkResult const r = rt.create_micromap(_ctx._device, &create_info, nullptr, &micromap);
    CC_ASSERT(r == VK_SUCCESS, "vkCreateMicromapEXT failed");

    auto const mask = VkDeviceAddress(scratch_alignment) - 1;
    info.dstMicromap = micromap;
    info.scratchData.deviceAddress = (scratch->_device_address + mask) & ~mask;

    // sg's barrier vocabulary has no micromap stage, and Vulkan builds micromaps in one of its own.
    // The tracking keeps sg's own state right, and two global barriers order the build against whatever wrote its
    // inputs and whatever reads its result; a micromap is built once per mesh, not per frame.
    track_buffer_access(*states, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    track_buffer_access(*descriptors, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    track_buffer_access(*result, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    track_buffer_access(*scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    flush_barriers();

    auto const before = VkMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
    };
    auto const before_dependency = VkDependencyInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
                                                    .memoryBarrierCount = 1,
                                                    .pMemoryBarriers = &before};
    vkCmdPipelineBarrier2(_buffer, &before_dependency);

    rt.cmd_build_micromaps(_buffer, 1, &info);

    auto const after = VkMemoryBarrier2{
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_MICROMAP_BUILD_BIT_EXT,
        .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
    };
    auto const after_dependency
        = VkDependencyInfo{.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &after};
    vkCmdPipelineBarrier2(_buffer, &after_dependency);

    return std::make_shared<vulkan_micromap>(_ctx, result, micromap, isize(sizes.micromapSize),
                                             isize(sizes.buildScratchSize),
                                             cc::vector<sg::micromap_usage>::create_copy_of(triangles.usage));
}

sg::blas_handle vulkan_command_list::raytracing_build_blas_aabbs(cc::span<sg::blas_aabbs const> geometries,
                                                                 sg::accel_build_flags flags,
                                                                 int /*hit_record_stride*/,
                                                                 sg::allocation_info const& storage)
{
    CC_ASSERT(_ctx.is_raytracing_supported(), "ray tracing is not supported on this device (check "
                                              "cmd.raytracing.is_supported())");
    CC_ASSERT(!geometries.empty(), "build_blas needs at least one geometry");

    auto geometry = blas_geometry();
    describe_aabbs(geometries, geometry);
    auto built = build_acceleration_structure(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, geometry.descs,
                                              geometry.primitive_counts, geometry.ranges, flags,
                                              sg::lifetime_scope::persistent, storage);
    for (auto const& in : geometry.inputs)
        track_buffer_access(*in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    record_acceleration_structure_build(built);

    // A structure nothing may refit is written by this build alone; see dx12_command_list::build_blas_common.
    if (!flags.has(sg::accel_build_flag::allow_update))
        freeze(built.result);

    return std::make_shared<vulkan_blas>(_ctx, built.result, built.accel, built.address, built.size_in_bytes,
                                         built.build_scratch_size_in_bytes, built.update_scratch_size_in_bytes, flags,
                                         int(geometries.size()));
}

void vulkan_command_list::refit_acceleration_structure(sg::blas const& target,
                                                       cc::span<VkAccelerationStructureGeometryKHR const> geometries,
                                                       cc::span<VkAccelerationStructureBuildRangeInfoKHR const> ranges)
{
    CC_ASSERT(dynamic_cast<vulkan_blas const*>(&target) != nullptr, "refit_blas: the BLAS is not a vulkan blas");
    auto const& blas = static_cast<vulkan_blas const&>(target);

    // Over-allocated by the alignment so the offset can be aligned up, as build_acceleration_structure does.
    auto const scratch_alignment
        = isize(_ctx.acceleration_structure_properties().minAccelerationStructureScratchOffsetAlignment);
    auto const scratch_raw = _ctx.transient.create_raw_buffer(target.update_scratch_size_in_bytes() + scratch_alignment,
                                                              sg::buffer_usage::readwrite_buffer);
    auto const scratch = std::dynamic_pointer_cast<vulkan_buffer const>(scratch_raw);
    CC_ASSERT(scratch != nullptr, "acceleration-structure scratch is not a vulkan buffer");
    auto scratch_address = scratch->_device_address;
    if (scratch_alignment > 1)
    {
        auto const mask = VkDeviceAddress(scratch_alignment) - 1;
        scratch_address = (scratch_address + mask) & ~mask;
    }

    // The flags must be the build's, and an update reads the structure from its source, which is itself.
    auto const info = VkAccelerationStructureBuildGeometryInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = to_vk_build_flags(target.build_flags()),
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR,
        .srcAccelerationStructure = blas._accel,
        .dstAccelerationStructure = blas._accel,
        .geometryCount = u32(geometries.size()),
        .pGeometries = geometries.data(),
        .scratchData = {.deviceAddress = scratch_address},
    };

    // The update reads and writes the structure, so it is ordered after every trace and build that read it before.
    track_buffer_access(*blas._vulkan_storage, sg::pipeline_stage_flag::accel_build,
                        sg::access_flag::accel_read | sg::access_flag::accel_write);
    track_buffer_access(*scratch, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    flush_barriers();

    VkAccelerationStructureBuildRangeInfoKHR const* range_ptr = ranges.data();
    _ctx._raytracing_functions.cmd_build_acceleration_structures(_buffer, 1, &info, &range_ptr);
}

void vulkan_command_list::raytracing_refit_blas_triangles(sg::blas const& target,
                                                          cc::span<sg::blas_triangles const> geometries)
{
    auto geometry = blas_geometry();
    describe_triangles(geometries, geometry);
    for (auto const& in : geometry.inputs)
        track_buffer_access(*in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    for (auto const& micromap : geometry.micromap_storage)
        track_buffer_access(*micromap, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    refit_acceleration_structure(target, geometry.descs, geometry.ranges);
}

void vulkan_command_list::raytracing_refit_blas_aabbs(sg::blas const& target, cc::span<sg::blas_aabbs const> geometries)
{
    auto geometry = blas_geometry();
    describe_aabbs(geometries, geometry);
    for (auto const& in : geometry.inputs)
        track_buffer_access(*in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    refit_acceleration_structure(target, geometry.descs, geometry.ranges);
}

sg::blas_build_sizes vulkan_context::query_blas_build_sizes(cc::span<sg::blas_triangles const> geometries,
                                                            sg::accel_build_flags flags) const
{
    auto geometry = blas_geometry();
    describe_triangles(geometries, geometry);
    return blas_sizes_of(geometry.descs, geometry.primitive_counts, flags);
}

sg::blas_build_sizes vulkan_context::query_blas_build_sizes(cc::span<sg::blas_aabbs const> geometries,
                                                            sg::accel_build_flags flags) const
{
    auto geometry = blas_geometry();
    describe_aabbs(geometries, geometry);
    return blas_sizes_of(geometry.descs, geometry.primitive_counts, flags);
}

sg::blas_build_sizes vulkan_context::blas_sizes_of(cc::span<VkAccelerationStructureGeometryKHR const> geometries,
                                                   cc::span<u32 const> primitive_counts,
                                                   sg::accel_build_flags flags) const
{
    CC_ASSERT(is_raytracing_supported(), "ray tracing is not supported on this device");
    auto const info = VkAccelerationStructureBuildGeometryInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = to_vk_build_flags(flags),
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = u32(geometries.size()),
        .pGeometries = geometries.data(),
    };
    auto sizes = VkAccelerationStructureBuildSizesInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    _raytracing_functions.get_build_sizes(_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info,
                                          primitive_counts.data(), &sizes);
    CC_ASSERT(sizes.accelerationStructureSize > 0, "the build-size query reported a zero-size result");
    return {.storage_in_bytes = isize(sizes.accelerationStructureSize),
            .build_scratch_in_bytes = isize(sizes.buildScratchSize),
            .update_scratch_in_bytes = isize(sizes.updateScratchSize)};
}

sg::micromap_build_sizes vulkan_context::query_micromap_build_sizes(sg::micromap_triangles const& triangles) const
{
    CC_ASSERT(is_opacity_micromap_supported(), "opacity micromaps are not supported on this device");
    auto geometry = micromap_geometry();
    describe_micromap(opacity_micromap_properties(), triangles, geometry);
    auto sizes = VkMicromapBuildSizesInfoEXT{.sType = VK_STRUCTURE_TYPE_MICROMAP_BUILD_SIZES_INFO_EXT};
    _raytracing_functions.get_micromap_build_sizes(_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                                   &geometry.info, &sizes);
    CC_ASSERT(sizes.micromapSize > 0, "the micromap build-size query reported a zero-size result");
    return {.storage_in_bytes = isize(sizes.micromapSize), .build_scratch_in_bytes = isize(sizes.buildScratchSize)};
}

sg::tlas_handle vulkan_command_list::raytracing_build_tlas(cc::span<sg::tlas_instance const> instances,
                                                           sg::accel_build_flags flags,
                                                           sg::lifetime_scope scope)
{
    return build_tlas_of(instances, nullptr, flags, scope);
}

sg::tlas_handle vulkan_command_list::raytracing_build_transient_tlas(cc::span<sg::tlas_instance_ref const> instances,
                                                                     sg::accel_build_flags flags)
{
    return build_tlas_of(instances, nullptr, flags, sg::lifetime_scope::transient);
}

sg::tlas_handle vulkan_command_list::raytracing_build_written_tlas(cc::span<sg::tlas_instance const> instances,
                                                                   sg::gpu_tlas_instances const& written,
                                                                   sg::accel_build_flags flags,
                                                                   sg::lifetime_scope scope)
{
    return build_tlas_of(instances, &written, flags, scope);
}

sg::tlas_handle vulkan_command_list::raytracing_build_written_transient_tlas(cc::span<sg::tlas_instance_ref const> instances,
                                                                             sg::gpu_tlas_instances const& written,
                                                                             sg::accel_build_flags flags)
{
    return build_tlas_of(instances, &written, flags, sg::lifetime_scope::transient);
}

// SGL's `accel.tlas_instance` is this record, as D3D12's D3D12_RAYTRACING_INSTANCE_DESC is.
static_assert(sizeof(sg::gpu_tlas_instance) == sizeof(VkAccelerationStructureInstanceKHR));
static_assert(VK_GEOMETRY_INSTANCE_DISABLE_OPACITY_MICROMAPS_EXT == 0x20, "accel.disable_micromaps names this flag");

template <class Instance>
sg::tlas_handle vulkan_command_list::build_tlas_of(cc::span<Instance const> instances,
                                                   sg::gpu_tlas_instances const* written,
                                                   sg::accel_build_flags flags,
                                                   sg::lifetime_scope scope)
{
    CC_ASSERT(_ctx.is_raytracing_supported(), "ray tracing is not supported on this device (check "
                                              "cmd.raytracing.is_supported())");
    auto const written_count = written == nullptr ? isize(0) : isize(written->count);
    CC_ASSERT(!instances.empty() || written_count > 0, "build_tlas needs at least one instance");
    auto const instance_count = instances.size() + written_count;

    // VkAccelerationStructureInstanceKHR and D3D12_RAYTRACING_INSTANCE_DESC are the same 64-byte record by design, so
    // this packing is the dx12 one with the flag names changed.
    cc::vector<VkAccelerationStructureInstanceKHR> instance_descs;
    cc::vector<sg::blas_handle> referenced_blases;
    cc::vector<vulkan_buffer_handle> referenced_storage;
    instance_descs.reserve(instances.size());
    // Each BLAS is collected once however many instances name it, and nothing per instance touches a reference count.
    // A held one is kept alive, and the storage of one not frozen is barriered for accel_read.
    // A borrowed BLAS is not kept: the TLAS is transient, and a BLAS dropped in its epoch is released once that retires.
    constexpr auto holds = std::is_same_v<Instance, sg::tlas_instance>;
    auto const build = sg::impl::next_tlas_build();

    for (auto const& inst : instances)
    {
        auto const* const blas = sg::impl::blas_of(inst);
        CC_ASSERT(blas != nullptr, "tlas_instance.blas is null");
        CC_ASSERT(!blas->is_expired(), "tlas_instance.blas is expired");
        CC_ASSERT(inst.instance_id < (1u << 24), "tlas_instance.instance_id must fit in 24 bits");
        CC_ASSERT(inst.hit_group_offset < (1u << 24), "tlas_instance.hit_group_offset must fit in 24 bits");
        auto const* const vk_blas = static_cast<vulkan_blas const*>(blas);
        if (sg::impl::first_take(*blas, build))
        {
            CC_ASSERT(dynamic_cast<vulkan_blas const*>(blas) != nullptr, "tlas_instance.blas is not a vulkan blas");
            if constexpr (holds)
                referenced_blases.push_back(inst.blas);
            if (!vk_blas->_vulkan_storage->is_frozen())
                referenced_storage.push_back(vk_blas->_vulkan_storage);
        }

        VkAccelerationStructureInstanceKHR d = {};
        for (int k = 0; k < 12; ++k) // both row-major 3x4: element k maps straight through
            (&d.transform.matrix[0][0])[k] = inst.transform[k];
        d.instanceCustomIndex = inst.instance_id;
        d.mask = inst.mask;
        d.instanceShaderBindingTableRecordOffset = inst.hit_group_offset;

        VkGeometryInstanceFlagsKHR iflags = 0;
        switch (inst.cull_mode)
        {
        case sg::instance_cull_mode::back:
            break; // default winding, no flag
        case sg::instance_cull_mode::front:
            iflags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FRONT_COUNTERCLOCKWISE_BIT_KHR;
            break;
        case sg::instance_cull_mode::none:
            iflags |= VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
            break;
        }
        if (inst.opaque_override.has_value())
            iflags |= inst.opaque_override.value()
                        ? VkGeometryInstanceFlagsKHR(VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR)
                        : VkGeometryInstanceFlagsKHR(VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR);
        if (!inst.uses_micromaps)
            iflags |= VkGeometryInstanceFlagsKHR(VK_GEOMETRY_INSTANCE_DISABLE_OPACITY_MICROMAPS_EXT);
        d.flags = iflags;
        d.accelerationStructureReference = u64(vk_blas->_address);

        instance_descs.push_back(d);
    }

    // The written records may name any BLAS of their tables, each held and read as a host instance's is.
    if (written != nullptr)
        for (auto const& table : written->tables)
            for (auto const& blas : table->blases())
                if (sg::impl::first_take(*blas, build))
                {
                    auto const* const vk_blas = dynamic_cast<vulkan_blas const*>(blas.get());
                    CC_ASSERT(vk_blas != nullptr, "a table's blas is not a vulkan blas");
                    referenced_blases.push_back(blas);
                    if (!vk_blas->_vulkan_storage->is_frozen())
                        referenced_storage.push_back(vk_blas->_vulkan_storage);
                }

    // The packed instances go into a transient build-input buffer, written by the inline upload path, and the written
    // records are copied after them.
    auto const desc_size = isize(sizeof(VkAccelerationStructureInstanceKHR));
    auto const instance_raw = _ctx.transient.create_raw_buffer(
        instance_count * desc_size, sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    auto const instance_buf = std::dynamic_pointer_cast<vulkan_buffer const>(instance_raw);
    CC_ASSERT(instance_buf != nullptr, "instance buffer is not a vulkan buffer");

    // The ordinary inline-upload seam, which tracks and flushes the copy_write itself.
    if (!instance_descs.empty())
        upload_bytes_to_buffer(instance_raw,
                               cc::as_bytes(cc::span<VkAccelerationStructureInstanceKHR const>(instance_descs)), 0);
    if (written_count > 0)
    {
        copy_buffer_region(written->records, instance_raw, written->offset_in_bytes, instances.size() * desc_size,
                           written_count * desc_size);
        keep_bound(written->records);
    }

    auto const geometry = VkAccelerationStructureGeometryKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry = {.instances = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
                                   .arrayOfPointers = VK_FALSE,
                                   .data = {.deviceAddress = instance_buf->_device_address}}},
    };
    u32 const primitive_count = u32(instance_count);
    auto const range = VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = primitive_count};

    auto built = build_acceleration_structure(
        VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, cc::span<VkAccelerationStructureGeometryKHR const>(&geometry, 1),
        cc::span<u32 const>(&primitive_count, 1), cc::span<VkAccelerationStructureBuildRangeInfoKHR const>(&range, 1),
        flags, scope);

    // The instance descs are an ordinary buffer read; each referenced BLAS is read *as* an acceleration structure.
    track_buffer_access(*instance_buf, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    for (auto const& s : referenced_storage)
        track_buffer_access(*s, sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    record_acceleration_structure_build(built);

    auto tlas = std::make_shared<vulkan_tlas>(_ctx, built.result, built.accel, built.address, built.size_in_bytes,
                                              built.build_scratch_size_in_bytes, built.update_scratch_size_in_bytes,
                                              flags, int(instance_count), cc::move(referenced_blases));
    if (scope == sg::lifetime_scope::transient)
    {
        sg::impl::set_scope(*tlas, scope);
        _ctx._transient_expiring_tlases.lock([&](cc::vector<std::weak_ptr<sg::tlas const>>& v) { v.push_back(tlas); });
    }
    return tlas;
}

void vulkan_command_list::record_acceleration_structure_build(built_acceleration_structure const& built)
{
    flush_barriers();

    VkAccelerationStructureBuildRangeInfoKHR const* range_ptr = built.ranges.data();
    _ctx._raytracing_functions.cmd_build_acceleration_structures(_buffer, 1, &built.info, &range_ptr);
}
} // namespace sg::backend::vulkan

namespace sg::backend::vulkan
{
void vulkan_command_list::raytracing_bind_pipeline(sg::raytracing_pipeline const& pipeline)
{
    keep_bound(pipeline.weak_from_this().lock());
    auto const* rp = dynamic_cast<vulkan_raytracing_pipeline const*>(&pipeline);
    CC_ASSERT(rp != nullptr, "raytracing_pipeline is not a vulkan raytracing_pipeline");

    auto const binding = VkDescriptorBufferBindingInfoEXT{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
        .address = _ctx._descriptor_heap.device_address(),
        .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
    };
    _ctx._descriptor_functions.cmd_bind_descriptor_buffers(_buffer, 1, &binding);
    vkCmdBindPipeline(_buffer, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, rp->_pipeline);

    _bound_pipeline_layout = rp->layout.get();
    _bound_pipeline_layout->bind_reserved(_buffer, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR,
                                          bind_debug_window(pipeline.footprint()));
    _bound_groups.clear_resize_to_filled(_bound_pipeline_layout->_groups.size(), nullptr);
    _bound_footprint = &pipeline.footprint();
    _bound_footprint_owner = &pipeline;
}

void vulkan_command_list::raytracing_bind_group(int group_index, sg::binding_group const& group)
{
    keep_bound(group.weak_from_this().lock());
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a raytracing pipeline before binding groups");
    CC_ASSERT(group_index >= 0 && group_index < int(_bound_groups.size()), "binding-group slot out of range for the "
                                                                           "bound pipeline layout");

    auto const* vg = dynamic_cast<vulkan_binding_group const*>(&group);
    CC_ASSERT(vg != nullptr, "binding_group is not a vulkan binding_group");
    CC_ASSERT(!(vg->transient && vg->creation_epoch != _ctx.current_epoch()),
              "transient binding_group used past its epoch (its descriptors have been recycled)");
    CC_ASSERTF(vg->layout == _bound_pipeline_layout->_groups[group_index], "{}",
               sg::impl::describe_layout_mismatch(group_index, _bound_pipeline_layout->_groups[group_index].get(),
                                                  vg->layout.get()));
    auto const pinned = vg->layout->group_index();
    CC_ASSERTF(!pinned.has_value() || pinned.value() == u32(group_index),
               "binding_group is pinned to group index {} by its bindings and cannot be bound at slot {}",
               pinned.value_or(0), group_index);

    _bound_groups[group_index] = vg;

    u32 const buffer_index = 0;
    auto const offset = VkDeviceSize(vg->range.offset);
    _ctx._descriptor_functions.cmd_set_descriptor_offsets(_buffer, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR,
                                                          _bound_pipeline_layout->_layout, u32(group_index), 1,
                                                          &buffer_index, &offset);
}

void vulkan_command_list::raytracing_dispatch_rays(sg::raytracing_shader_table const& table,
                                                   sg::raygen_index raygen,
                                                   int width,
                                                   int height,
                                                   int depth)
{
    CC_ASSERT(width >= 1 && height >= 1 && depth >= 1, "dispatch_rays dimensions must be >= 1");
    CC_ASSERT(i64(width) * i64(height) * i64(depth) <= (i64(1) << 30), "dispatch_rays exceeds the 2^30 "
                                                                       "total-thread limit");
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a raytracing pipeline before dispatch_rays");
    CC_ASSERT(!_in_render_pass, "dispatch_rays must not be recorded inside a rendering scope; close the scope first");

    auto const* vt = dynamic_cast<vulkan_raytracing_shader_table const*>(&table);
    CC_ASSERT(vt != nullptr, "raytracing_shader_table is not a vulkan shader table");

    // Declare each bound group's accesses at the raytracing stage — a bound TLAS surfaces as accel_read — the same
    // rhythm as compute_dispatch.
    bind_software_trace(*_bound_pipeline_layout, _bound_groups, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR);
    declare_group_accesses(_bound_groups, _bound_footprint, sg::pipeline_stage_flag::raytracing);
    declare_array_accesses(_bound_groups, _bound_footprint, _bound_footprint_owner, sg::pipeline_stage_flag::raytracing,
                           _compute_arrays);

    // The shader table buffer is read by the fixed-function ray dispatch.
    track_buffer_access(*vt->buffer, sg::pipeline_stage_flag::raytracing, sg::access_flag::shader_read);
    flush_barriers();

    auto const raygen_region = vt->raygen_record(raygen);
    _ctx._raytracing_functions.cmd_trace_rays(_buffer, &raygen_region, &vt->miss_table, &vt->hit_table,
                                              &vt->callable_table, u32(width), u32(height), u32(depth));
}
} // namespace sg::backend::vulkan

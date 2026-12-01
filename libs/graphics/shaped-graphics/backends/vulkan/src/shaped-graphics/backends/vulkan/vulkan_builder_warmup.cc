// The BVH builder's warm-up: one throwaway BLAS build, recorded on a thread of its own and never submitted.
// docs/bugs-external/intel-d3d12-first-acceleration-structure-build-compiles-per-executable is why.

#include <clean-core/common/log.hh>
#include <clean-core/common/profiling.hh>
#include <clean-core/common/time.hh>
#include <clean-core/common/utility.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>

namespace sg::backend::vulkan
{
namespace
{
/// A buffer on device-local memory whose address is taken; null handles where creating it failed part-way.
struct warmup_buffer
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;

    [[nodiscard]] bool is_valid() const { return address != 0; }
};
} // namespace

/// Records one single-triangle BLAS build on a pool of its own and destroys everything unsubmitted.
/// Every object is made on the device directly, so nothing of sg's resource tracking sees it.
/// It reads only what creation settled, so it runs beside anything the context does until shutdown joins it.
void vulkan_context::record_throwaway_build() const
{
    CC_RECORD_SCOPE("sg.vulkan.builder_warmup");
    auto const start = cc::current_time_steady_secs();
    auto const& rt = _raytracing_functions;
    auto const device = _device;

    auto const create_buffer = [&](warmup_buffer& out, VkDeviceSize size, VkBufferUsageFlags usage)
    {
        auto const info = VkBufferCreateInfo{
            .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
            .size = size,
            .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        };
        if (vkCreateBuffer(device, &info, nullptr, &out.buffer) != VK_SUCCESS)
            return;
        auto requirements = VkMemoryRequirements{};
        vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
        auto const type = find_memory_type(u32(requirements.memoryTypeBits), VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (type == UINT32_MAX)
            return;
        auto const flags = VkMemoryAllocateFlagsInfo{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
            .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT,
        };
        auto const allocation = VkMemoryAllocateInfo{
            .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
            .pNext = &flags,
            .allocationSize = requirements.size,
            .memoryTypeIndex = type,
        };
        if (vkAllocateMemory(device, &allocation, nullptr, &out.memory) != VK_SUCCESS
            || vkBindBufferMemory(device, out.buffer, out.memory, 0) != VK_SUCCESS)
            return;
        auto const address
            = VkBufferDeviceAddressInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = out.buffer};
        out.address = vkGetBufferDeviceAddress(device, &address);
    };
    auto const destroy_buffer = [&](warmup_buffer const& b)
    {
        if (b.buffer != VK_NULL_HANDLE)
            vkDestroyBuffer(device, b.buffer, nullptr);
        if (b.memory != VK_NULL_HANDLE)
            vkFreeMemory(device, b.memory, nullptr);
    };

    // Every object is destroyed at scope exit in the reverse of its creation, the structure before the buffer under
    // it, and the pool, which frees its command buffer, last.
    VkCommandPool pool = VK_NULL_HANDLE;
    auto const pool_info = VkCommandPoolCreateInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT,
        .queueFamilyIndex = _queue_family_index,
    };
    if (vkCreateCommandPool(device, &pool_info, nullptr, &pool) != VK_SUCCESS)
    {
        CC_LOG_DEBUG("the BVH builder's warm-up found no command pool to record on; the first build pays the compile");
        return;
    }
    CC_DEFER
    {
        vkDestroyCommandPool(device, pool, nullptr);
    };

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    auto const cmd_info = VkCommandBufferAllocateInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    auto const begin_info = VkCommandBufferBeginInfo{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (vkAllocateCommandBuffers(device, &cmd_info, &cmd) != VK_SUCCESS
        || vkBeginCommandBuffer(cmd, &begin_info) != VK_SUCCESS)
    {
        CC_LOG_DEBUG("the BVH builder's warm-up found no command buffer to record on; the first build pays the "
                     "compile");
        return;
    }

    // the triangle's contents are never read, since the command buffer is never submitted
    auto vertices = warmup_buffer{};
    CC_DEFER
    {
        destroy_buffer(vertices);
    };
    create_buffer(vertices, 36, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);

    auto geometry = VkAccelerationStructureGeometryKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
        .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
    };
    geometry.geometry.triangles = VkAccelerationStructureGeometryTrianglesDataKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
        .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
        .vertexData = {.deviceAddress = vertices.address},
        .vertexStride = 12,
        .maxVertex = 2,
        .indexType = VK_INDEX_TYPE_NONE_KHR,
    };
    auto build = VkAccelerationStructureBuildGeometryInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = 1,
        .pGeometries = &geometry,
    };
    auto const primitive_count = u32(1);
    auto sizes = VkAccelerationStructureBuildSizesInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    rt.get_build_sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &build, &primitive_count, &sizes);

    // the scratch address must be aligned, and a buffer's own address need not be
    auto const scratch_alignment
        = VkDeviceSize(_acceleration_structure_properties.minAccelerationStructureScratchOffsetAlignment);
    auto result = warmup_buffer{};
    CC_DEFER
    {
        destroy_buffer(result);
    };
    create_buffer(result, sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR);
    auto scratch = warmup_buffer{};
    CC_DEFER
    {
        destroy_buffer(scratch);
    };
    create_buffer(scratch, sizes.buildScratchSize + scratch_alignment, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    if (!vertices.is_valid() || !result.is_valid() || !scratch.is_valid())
    {
        CC_LOG_DEBUG("the BVH builder's warm-up could not create its buffers; the first build pays the compile");
        return;
    }

    VkAccelerationStructureKHR accel = VK_NULL_HANDLE;
    auto const accel_info = VkAccelerationStructureCreateInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = result.buffer,
        .size = sizes.accelerationStructureSize,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
    };
    if (rt.create_acceleration_structure(device, &accel_info, nullptr, &accel) != VK_SUCCESS)
    {
        CC_LOG_DEBUG("the BVH builder's warm-up could not create its structure; the first build pays the compile");
        return;
    }
    CC_DEFER
    {
        rt.destroy_acceleration_structure(device, accel, nullptr);
    };

    auto scratch_address = scratch.address;
    if (scratch_alignment > 1)
        scratch_address = (scratch_address + scratch_alignment - 1) & ~(scratch_alignment - 1);
    build.dstAccelerationStructure = accel;
    build.scratchData.deviceAddress = scratch_address;
    auto const range = VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = primitive_count};
    auto const* const ranges = &range;
    rt.cmd_build_acceleration_structures(cmd, 1, &build, &ranges);
    vkEndCommandBuffer(cmd);
    CC_LOG_DEBUG("the BVH builder's warm-up recorded its build in {:.3f} s", cc::current_time_steady_secs() - start);
}

void vulkan_context::warm_up_builder()
{
    _builder_warmup.start([this] { record_throwaway_build(); });
}
} // namespace sg::backend::vulkan

// Builds a BLAS and a TLAS and ray-queries them in one command buffer of a fresh command pool, four ways:
//   fresh      the command buffer is recorded once;
//   kept       it first records another BLAS build and is never ended, then the pool is reset;
//   recording  the same, but what that build referenced is destroyed before the reset;
//   ended      the same as recording, but the command buffer is ended before anything is destroyed.
// usage: repro <query.spv> <fresh|kept|recording|ended> [vendor hex, default 8086]
// Prints how many of the 64 rays hit the square.
// Exits 0 when all do, 1 when none do or the device is lost, and 2 otherwise or on any other failure.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include <vulkan/vulkan.h>

#define CHECK_VK(x)                                                     \
    do                                                                  \
    {                                                                   \
        VkResult const r_ = (x);                                        \
        if (r_ != VK_SUCCESS)                                           \
        {                                                               \
            std::printf("%s failed: %d\n", #x, static_cast<int>(r_));  \
            std::exit(2);                                               \
        }                                                               \
    } while (0)

namespace
{
VkDevice device;
VkPhysicalDevice physical;
PFN_vkGetAccelerationStructureBuildSizesKHR get_sizes;
PFN_vkCreateAccelerationStructureKHR create_as;
PFN_vkCmdBuildAccelerationStructuresKHR cmd_build;
PFN_vkGetAccelerationStructureDeviceAddressKHR as_address;

struct buffer
{
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceAddress address = 0;
};

buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool host)
{
    buffer b;
    VkBufferCreateInfo info = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    CHECK_VK(vkCreateBuffer(device, &info, nullptr, &b.handle));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, b.handle, &req);
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    VkMemoryPropertyFlags const want = host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)
                                            : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = UINT32_MAX;
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
        {
            type = i;
            break;
        }
    if (type == UINT32_MAX)
    {
        std::printf("no memory type\n");
        std::exit(2);
    }
    VkMemoryAllocateFlagsInfo flags = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    VkMemoryAllocateInfo alloc = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &flags};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    CHECK_VK(vkAllocateMemory(device, &alloc, nullptr, &b.memory));
    CHECK_VK(vkBindBufferMemory(device, b.handle, b.memory, 0));
    if (host)
        CHECK_VK(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    VkBufferDeviceAddressInfo address = {VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO};
    address.buffer = b.handle;
    b.address = vkGetBufferDeviceAddress(device, &address);
    return b;
}

struct structure
{
    VkAccelerationStructureKHR handle = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    buffer storage;
    buffer scratch;
};

PFN_vkDestroyAccelerationStructureKHR destroy_as;

void destroy(buffer const& b)
{
    vkDestroyBuffer(device, b.handle, nullptr);
    vkFreeMemory(device, b.memory, nullptr);
}

// Records one build of `geometry` into `cmd`, with storage and scratch of its own.
structure record_build(VkCommandBuffer cmd, VkAccelerationStructureTypeKHR type, VkAccelerationStructureGeometryKHR const& geometry,
                       uint32_t primitives, VkBuildAccelerationStructureFlagsKHR flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR)
{
    VkAccelerationStructureBuildGeometryInfoKHR info = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    info.type = type;
    info.flags = flags;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR sizes = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    get_sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &sizes);

    auto const storage = make_buffer(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
    auto const scratch = make_buffer(sizes.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    VkAccelerationStructureCreateInfoKHR create = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR};
    create.buffer = storage.handle;
    create.size = sizes.accelerationStructureSize;
    create.type = type;
    structure s;
    s.storage = storage;
    s.scratch = scratch;
    CHECK_VK(create_as(device, &create, nullptr, &s.handle));
    VkAccelerationStructureDeviceAddressInfoKHR address = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR};
    address.accelerationStructure = s.handle;
    s.address = as_address(device, &address);

    info.dstAccelerationStructure = s.handle;
    info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress(255);
    VkAccelerationStructureBuildRangeInfoKHR const range = {primitives, 0, 0, 0};
    VkAccelerationStructureBuildRangeInfoKHR const* ranges = &range;
    cmd_build(cmd, 1, &info, &ranges);
    return s;
}

VkAccelerationStructureGeometryKHR triangles_of(buffer const& vertices)
{
    VkAccelerationStructureGeometryKHR g = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    g.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    g.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
    g.geometry.triangles.vertexData.deviceAddress = vertices.address;
    g.geometry.triangles.vertexStride = 12;
    g.geometry.triangles.maxVertex = 5;
    g.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
    return g;
}

void build_barrier(VkCommandBuffer cmd, VkPipelineStageFlags dst, VkAccessFlags dst_access)
{
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR;
    b.dstAccessMask = dst_access;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, dst, 0, 1, &b, 0, nullptr, 0, nullptr);
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 3)
        return 2;
    char const* const mode = argv[2];
    uint32_t const vendor = argc > 3 ? uint32_t(std::strtoul(argv[3], nullptr, 16)) : 0x8086;

    std::vector<char> spirv;
    {
        FILE* f = std::fopen(argv[1], "rb");
        if (!f)
            return 2;
        char chunk[4096];
        for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
            spirv.insert(spirv.end(), chunk, chunk + n);
        std::fclose(f);
    }

    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo instance_info = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    VkInstance instance;
    CHECK_VK(vkCreateInstance(&instance_info, nullptr, &instance));
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    physical = VK_NULL_HANDLE;
    for (auto d : devices)
    {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        if (p.vendorID == vendor)
        {
            physical = d;
            std::printf("device: %s, driver %u\n", p.deviceName, p.driverVersion);
            break;
        }
    }
    if (physical == VK_NULL_HANDLE)
    {
        std::printf("no device of vendor %04x\n", vendor);
        return 2;
    }

    uint32_t family = 0;
    {
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
        std::vector<VkQueueFamilyProperties> families(count);
        vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
        for (uint32_t i = 0; i < count; ++i)
            if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
            {
                family = i;
                break;
            }
    }
    VkPhysicalDeviceRayQueryFeaturesKHR ray_query = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    ray_query.rayQuery = VK_TRUE;
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as_features = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &ray_query};
    as_features.accelerationStructure = VK_TRUE;
    VkPhysicalDeviceVulkan12Features v12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &as_features};
    v12.bufferDeviceAddress = VK_TRUE;
    float const priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    char const* const extensions[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                      VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    VkDeviceCreateInfo device_info = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &v12};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = 3;
    device_info.ppEnabledExtensionNames = extensions;
    CHECK_VK(vkCreateDevice(physical, &device_info, nullptr, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    get_sizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR"));
    create_as = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR"));
    cmd_build = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR"));
    destroy_as = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR"));
    as_address = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(
        vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR"));

    // The scene: the square [0, 4]^2 at z = 0 as two triangles.
    float const square[] = {0, 0, 0, 4, 0, 0, 0, 4, 0, 4, 0, 0, 4, 4, 0, 0, 4, 0};
    auto const build_input = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    auto const vertices = make_buffer(sizeof square, build_input, true);
    std::memcpy(vertices.mapped, square, sizeof square);
    auto const instances = make_buffer(sizeof(VkAccelerationStructureInstanceKHR), build_input, true);
    auto const hits = make_buffer(64 * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);
    std::memset(hits.mapped, 0, 64 * 4);

    // The ray-query pipeline.
    VkDescriptorSetLayoutBinding const bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo set_info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 2;
    set_info.pBindings = bindings;
    VkDescriptorSetLayout set_layout;
    CHECK_VK(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout));
    VkPipelineLayoutCreateInfo layout_info = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    VkPipelineLayout layout;
    CHECK_VK(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout));
    VkShaderModuleCreateInfo module_info = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = spirv.size();
    module_info.pCode = reinterpret_cast<uint32_t const*>(spirv.data());
    VkShaderModule module;
    CHECK_VK(vkCreateShaderModule(device, &module_info, nullptr, &module));
    VkComputePipelineCreateInfo pipeline_info = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main", nullptr};
    pipeline_info.layout = layout;
    VkPipeline pipeline;
    CHECK_VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline));
    VkDescriptorPoolSize const pool_sizes[] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo descriptor_pool_info = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptor_pool_info.maxSets = 1;
    descriptor_pool_info.poolSizeCount = 2;
    descriptor_pool_info.pPoolSizes = pool_sizes;
    VkDescriptorPool descriptor_pool;
    CHECK_VK(vkCreateDescriptorPool(device, &descriptor_pool_info, nullptr, &descriptor_pool));
    VkDescriptorSetAllocateInfo set_alloc = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set_alloc.descriptorPool = descriptor_pool;
    set_alloc.descriptorSetCount = 1;
    set_alloc.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    CHECK_VK(vkAllocateDescriptorSets(device, &set_alloc, &set));

    // A fresh pool and its one command buffer.
    VkCommandPoolCreateInfo pool_info = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool_info.queueFamilyIndex = family;
    VkCommandPool pool;
    CHECK_VK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));
    VkCommandBufferAllocateInfo cmd_alloc = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cmd_alloc.commandPool = pool;
    cmd_alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd_alloc.commandBufferCount = 2;
    VkCommandBuffer allocated[2];
    CHECK_VK(vkAllocateCommandBuffers(device, &cmd_alloc, allocated));
    VkCommandBuffer const cmd = allocated[0];
    VkCommandBuffer const pre = allocated[1]; // recorded at submit, with what must run ahead of `cmd`
    VkCommandBufferBeginInfo begin = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    if (std::strcmp(mode, "fresh") != 0)
    {
        // The recording that is thrown away: a BLAS build of its own, then the pool is reset with or without an end.
        CHECK_VK(vkBeginCommandBuffer(cmd, &begin));
        // One triangle with no flags, unlike the build that follows, as the dropped list that met it recorded.
        auto one = triangles_of(vertices);
        one.flags = 0;
        one.geometry.triangles.maxVertex = 2;
        auto const thrown = record_build(cmd, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, one, 1, 0);
        if (std::strcmp(mode, "ended") == 0)
            CHECK_VK(vkEndCommandBuffer(cmd));
        // What the recording built goes before the pool is reset, as a structure nobody holds any more does.
        if (std::strcmp(mode, "kept") != 0)
        {
            destroy_as(device, thrown.handle, nullptr);
            destroy(thrown.storage);
            destroy(thrown.scratch);
        }
        CHECK_VK(vkResetCommandPool(device, pool, 0));
    }

    // The real work: a BLAS, a TLAS over it, and the query, in one command buffer.
    CHECK_VK(vkBeginCommandBuffer(cmd, &begin));
    auto const blas = record_build(cmd, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, triangles_of(vertices), 2);
    VkAccelerationStructureInstanceKHR placed = {};
    placed.transform.matrix[0][0] = placed.transform.matrix[1][1] = placed.transform.matrix[2][2] = 1.0f;
    placed.mask = 0xFF;
    placed.accelerationStructureReference = blas.address;
    std::memcpy(instances.mapped, &placed, sizeof placed);
    build_barrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);
    VkAccelerationStructureGeometryKHR top = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    top.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
    top.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
    top.geometry.instances.data.deviceAddress = instances.address;
    auto const tlas = record_build(cmd, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, top, 1);
    build_barrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR);

    VkWriteDescriptorSetAccelerationStructureKHR as_write = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR};
    as_write.accelerationStructureCount = 1;
    as_write.pAccelerationStructures = &tlas.handle;
    VkDescriptorBufferInfo const hits_info = {hits.handle, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &as_write}, {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}};
    writes[0].dstSet = set;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    writes[1].dstSet = set;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &hits_info;
    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    vkCmdDispatch(cmd, 1, 1, 1);
    VkMemoryBarrier to_host = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    to_host.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    to_host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, nullptr, 0, nullptr);
    CHECK_VK(vkEndCommandBuffer(cmd));

    CHECK_VK(vkBeginCommandBuffer(pre, &begin));
    VkMemoryBarrier entry = {VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    entry.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    entry.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(pre, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &entry, 0, nullptr, 0, nullptr);
    CHECK_VK(vkEndCommandBuffer(pre));
    VkCommandBuffer const both[2] = {pre, cmd};
    VkSubmitInfo submit = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 2;
    submit.pCommandBuffers = both;
    CHECK_VK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    if (VkResult const waited = vkQueueWaitIdle(queue); waited != VK_SUCCESS)
    {
        std::printf("%s: the device was lost (%d)\n", mode, static_cast<int>(waited));
        return waited == VK_ERROR_DEVICE_LOST ? 1 : 2;
    }

    auto hit = 0;
    for (auto i = 0; i < 64; ++i)
        hit += static_cast<uint32_t const*>(hits.mapped)[i] != 0 ? 1 : 0;
    std::printf("%s: %d of 64 rays hit\n", mode, hit);
    return hit == 64 ? 0 : hit == 0 ? 1 : 2;
}

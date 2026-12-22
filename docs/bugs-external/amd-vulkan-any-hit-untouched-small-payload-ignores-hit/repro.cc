// A vulkan ray-tracing pipeline built from SPIR-V modules given one per stage, run over a launch of 4 x 1 rays.
// The scene is one triangle at z = 0, in front of every ray that starts at z < 0 and looks along +z.
// The bindings are the ones SGL's modules declare: set 0 binding 1 is a storage buffer of four ints, the result,
// and set 3 binding 22 a uniform buffer whose first uvec4 holds the top level's device address in .xy.
//
// Standalone: Vulkan's headers and loader, plus the C++ standard library.
//
// usage: repro.exe raygen=<rg.spv> miss=<ms.spv>... hit=<closest.spv|->,<any.spv|->... [--device <substring> | --device-index <n>] [--expect <n>]
// Without either, the first discrete device; `--device-index` counts vkEnumeratePhysicalDevices' order from 0.
// Each `miss` and each `hit` is one ray type's, in order; `-` leaves a hit group's stage out.
// Each module's entry point is the first OpEntryPoint it declares.
// Prints the four words and the device; exits 0 when all four are `--expect` (or always, without it), 1 when not,
// 2 when the launch could not run, and 3 when no device's name holds the substring.

#define _CRT_SECURE_NO_WARNINGS
#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define CHECK_VK(expr)                                                                       \
    do                                                                                       \
    {                                                                                        \
        if (VkResult r_ = (expr); r_ != VK_SUCCESS)                                          \
        {                                                                                    \
            std::printf("FAILED: %s returned %d (line %d)\n", #expr, int(r_), __LINE__);     \
            std::exit(2);                                                                    \
        }                                                                                    \
    } while (0)

namespace
{
constexpr uint32_t count = 4;

VkDevice g_device = VK_NULL_HANDLE;
VkPhysicalDeviceMemoryProperties g_memory = {};

PFN_vkGetAccelerationStructureBuildSizesKHR p_build_sizes = nullptr;
PFN_vkCreateAccelerationStructureKHR p_create_as = nullptr;
PFN_vkCmdBuildAccelerationStructuresKHR p_cmd_build = nullptr;
PFN_vkGetAccelerationStructureDeviceAddressKHR p_as_address = nullptr;
PFN_vkCreateRayTracingPipelinesKHR p_create_rt = nullptr;
PFN_vkGetRayTracingShaderGroupHandlesKHR p_handles = nullptr;
PFN_vkCmdTraceRaysKHR p_trace = nullptr;

struct buffer_t
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceAddress address = 0;
};

/// A host-visible, coherent buffer with a device address, zeroed or filled with `data`.
buffer_t make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, void const* data = nullptr)
{
    auto out = buffer_t{};
    auto const info = VkBufferCreateInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                         .size = size,
                                         .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
    CHECK_VK(vkCreateBuffer(g_device, &info, nullptr, &out.buffer));
    auto req = VkMemoryRequirements{};
    vkGetBufferMemoryRequirements(g_device, out.buffer, &req);
    auto type = UINT32_MAX;
    auto const wanted = VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    for (uint32_t i = 0; i < g_memory.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) && (g_memory.memoryTypes[i].propertyFlags & wanted) == wanted)
        {
            type = i;
            break;
        }
    if (type == UINT32_MAX)
    {
        std::printf("FAILED: no host-visible coherent memory\n");
        std::exit(2);
    }
    auto const flags = VkMemoryAllocateFlagsInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                                 .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
    auto const alloc = VkMemoryAllocateInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                            .pNext = &flags,
                                            .allocationSize = req.size,
                                            .memoryTypeIndex = type};
    CHECK_VK(vkAllocateMemory(g_device, &alloc, nullptr, &out.memory));
    CHECK_VK(vkBindBufferMemory(g_device, out.buffer, out.memory, 0));
    CHECK_VK(vkMapMemory(g_device, out.memory, 0, VK_WHOLE_SIZE, 0, &out.mapped));
    if (data != nullptr)
        std::memcpy(out.mapped, data, size_t(size));
    else
        std::memset(out.mapped, 0, size_t(size));
    auto const address = VkBufferDeviceAddressInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = out.buffer};
    out.address = vkGetBufferDeviceAddress(g_device, &address);
    return out;
}

struct module_t
{
    std::vector<uint32_t> words;
    std::string entry;
};

/// A SPIR-V file and the name of its first entry point.
module_t read_module(std::string const& path)
{
    auto* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr)
    {
        std::printf("FAILED: cannot open %s\n", path.c_str());
        std::exit(2);
    }
    std::fseek(f, 0, SEEK_END);
    auto const size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    auto out = module_t{std::vector<uint32_t>(size_t(size) / 4), {}};
    std::fread(out.words.data(), 4, out.words.size(), f);
    std::fclose(f);
    for (size_t i = 5; i < out.words.size();)
    {
        auto const length = out.words[i] >> 16;
        if ((out.words[i] & 0xffff) == 15) // OpEntryPoint: model, id, then the name
        {
            out.entry = reinterpret_cast<char const*>(&out.words[i + 3]);
            break;
        }
        i += length == 0 ? 1 : length;
    }
    return out;
}

VkShaderModule make_shader(module_t const& m)
{
    auto const info = VkShaderModuleCreateInfo{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                               .codeSize = m.words.size() * 4,
                                               .pCode = m.words.data()};
    auto out = VkShaderModule(VK_NULL_HANDLE);
    CHECK_VK(vkCreateShaderModule(g_device, &info, nullptr, &out));
    return out;
}

/// Records, submits and waits for whatever `record` writes into one command buffer.
template <class F>
void submit(VkQueue queue, VkCommandPool pool, F&& record)
{
    auto const alloc = VkCommandBufferAllocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                   .commandPool = pool,
                                                   .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                   .commandBufferCount = 1};
    auto cmd = VkCommandBuffer(VK_NULL_HANDLE);
    CHECK_VK(vkAllocateCommandBuffers(g_device, &alloc, &cmd));
    auto const begin = VkCommandBufferBeginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                                .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK_VK(vkBeginCommandBuffer(cmd, &begin));
    record(cmd);
    CHECK_VK(vkEndCommandBuffer(cmd));
    auto const si = VkSubmitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    CHECK_VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    CHECK_VK(vkQueueWaitIdle(queue));
}

void barrier(VkCommandBuffer cmd)
{
    auto const b = VkMemoryBarrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                   .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                   .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0,
                         nullptr);
}

/// One acceleration structure built from `geometry`, and its device address.
VkDeviceAddress build(VkQueue queue, VkCommandPool pool, VkAccelerationStructureTypeKHR type,
                      VkAccelerationStructureGeometryKHR const& geometry, std::vector<buffer_t>& keep)
{
    auto info = VkAccelerationStructureBuildGeometryInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                                                            .type = type,
                                                            .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
                                                            .geometryCount = 1,
                                                            .pGeometries = &geometry};
    auto const primitives = 1u;
    auto sizes = VkAccelerationStructureBuildSizesInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    p_build_sizes(g_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &sizes);
    auto const storage = make_buffer(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR);
    auto const scratch = make_buffer(sizes.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    keep.push_back(storage);
    keep.push_back(scratch);
    auto const create = VkAccelerationStructureCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
                                                             .buffer = storage.buffer,
                                                             .size = sizes.accelerationStructureSize,
                                                             .type = type};
    auto as = VkAccelerationStructureKHR(VK_NULL_HANDLE);
    CHECK_VK(p_create_as(g_device, &create, nullptr, &as));
    info.dstAccelerationStructure = as;
    info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress(255);
    auto const range = VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = 1};
    auto const* const ranges = &range;
    submit(queue, pool, [&](VkCommandBuffer cmd) {
        p_cmd_build(cmd, 1, &info, &ranges);
        barrier(cmd);
    });
    auto const address = VkAccelerationStructureDeviceAddressInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = as};
    return p_as_address(g_device, &address);
}

VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a)
{
    return (v + a - 1) / a * a;
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string raygen;
    std::vector<std::string> misses;
    std::vector<std::pair<std::string, std::string>> hits;
    char const* wanted = nullptr;
    auto index = -1;
    auto expect = INT32_MIN;
    for (int i = 1; i < argc; ++i)
    {
        auto const a = std::string(argv[i]);
        if (a.rfind("raygen=", 0) == 0)
            raygen = a.substr(7);
        else if (a.rfind("miss=", 0) == 0)
            misses.push_back(a.substr(5));
        else if (a.rfind("hit=", 0) == 0 && a.find(',') != std::string::npos)
        {
            auto const comma = a.find(',');
            hits.emplace_back(a.substr(4, comma - 4), a.substr(comma + 1));
        }
        else if (a == "--device" && i + 1 < argc)
            wanted = argv[++i];
        else if (a == "--device-index" && i + 1 < argc)
            index = std::atoi(argv[++i]);
        else if (a == "--expect" && i + 1 < argc)
            expect = std::atoi(argv[++i]);
        else
        {
            std::printf("unknown argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (raygen.empty() || misses.empty() || hits.empty())
    {
        std::printf("usage: repro.exe raygen=<rg.spv> miss=<ms.spv>... hit=<closest.spv|->,<any.spv|->... "
                    "[--device <substring> | --device-index <n>] [--expect <n>]\n");
        return 2;
    }

    auto const app = VkApplicationInfo{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    auto const instance_info = VkInstanceCreateInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    auto instance = VkInstance(VK_NULL_HANDLE);
    CHECK_VK(vkCreateInstance(&instance_info, nullptr, &instance));

    auto n = 0u;
    CHECK_VK(vkEnumeratePhysicalDevices(instance, &n, nullptr));
    auto physicals = std::vector<VkPhysicalDevice>(n);
    CHECK_VK(vkEnumeratePhysicalDevices(instance, &n, physicals.data()));
    auto physical = VkPhysicalDevice(VK_NULL_HANDLE);
    auto properties = VkPhysicalDeviceProperties{};
    for (size_t d = 0; d < physicals.size(); ++d)
    {
        auto const p = physicals[d];
        vkGetPhysicalDeviceProperties(p, &properties);
        if (index >= 0                ? int(d) == index
            : wanted == nullptr ? properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                                : std::strstr(properties.deviceName, wanted) != nullptr)
        {
            physical = p;
            break;
        }
    }
    if (physical == VK_NULL_HANDLE)
        return 3;
    auto rt_properties = VkPhysicalDeviceRayTracingPipelinePropertiesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR};
    auto driver = VkPhysicalDeviceDriverProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES,
                                                   .pNext = &rt_properties};
    auto properties2 = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &properties2);
    properties = properties2.properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &g_memory);

    auto family = UINT32_MAX;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, nullptr);
    auto families = std::vector<VkQueueFamilyProperties>(n);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &n, families.data());
    for (uint32_t i = 0; i < n; ++i)
        if (families[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
        {
            family = i;
            break;
        }

    auto rt_features = VkPhysicalDeviceRayTracingPipelineFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, .rayTracingPipeline = VK_TRUE};
    auto as_features = VkPhysicalDeviceAccelerationStructureFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        .pNext = &rt_features,
        .accelerationStructure = VK_TRUE};
    auto vk13 = VkPhysicalDeviceVulkan13Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                 .pNext = &as_features,
                                                 .maintenance4 = VK_TRUE};
    auto vk12 = VkPhysicalDeviceVulkan12Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                 .pNext = &vk13,
                                                 .bufferDeviceAddress = VK_TRUE};
    auto const priority = 1.0f;
    auto const queue_info = VkDeviceQueueCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                                    .queueFamilyIndex = family,
                                                    .queueCount = 1,
                                                    .pQueuePriorities = &priority};
    char const* const extensions[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
                                      VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME};
    auto const device_info = VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                                .pNext = &vk12,
                                                .queueCreateInfoCount = 1,
                                                .pQueueCreateInfos = &queue_info,
                                                .enabledExtensionCount = 3,
                                                .ppEnabledExtensionNames = extensions};
    CHECK_VK(vkCreateDevice(physical, &device_info, nullptr, &g_device));
    auto queue = VkQueue(VK_NULL_HANDLE);
    vkGetDeviceQueue(g_device, family, 0, &queue);
#define LOAD(p, name) p = reinterpret_cast<decltype(p)>(vkGetDeviceProcAddr(g_device, name))
    LOAD(p_build_sizes, "vkGetAccelerationStructureBuildSizesKHR");
    LOAD(p_create_as, "vkCreateAccelerationStructureKHR");
    LOAD(p_cmd_build, "vkCmdBuildAccelerationStructuresKHR");
    LOAD(p_as_address, "vkGetAccelerationStructureDeviceAddressKHR");
    LOAD(p_create_rt, "vkCreateRayTracingPipelinesKHR");
    LOAD(p_handles, "vkGetRayTracingShaderGroupHandlesKHR");
    LOAD(p_trace, "vkCmdTraceRaysKHR");
#undef LOAD

    auto const pool_info = VkCommandPoolCreateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    auto pool = VkCommandPool(VK_NULL_HANDLE);
    CHECK_VK(vkCreateCommandPool(g_device, &pool_info, nullptr, &pool));

    // the scene: one triangle, one instance of it
    std::vector<buffer_t> keep;
    float const triangle[] = {-1.0f, -1.0f, 0.0f, 40.0f, -1.0f, 0.0f, -1.0f, 40.0f, 0.0f};
    auto const input = VkBufferUsageFlags(VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
    auto const vertices = make_buffer(sizeof(triangle), input, triangle);
    auto blas_geometry = VkAccelerationStructureGeometryKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                                                            .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR};
    blas_geometry.geometry.triangles = VkAccelerationStructureGeometryTrianglesDataKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
        .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
        .vertexData = {.deviceAddress = vertices.address},
        .vertexStride = 12,
        .maxVertex = 2,
        .indexType = VK_INDEX_TYPE_NONE_KHR};
    auto const blas = build(queue, pool, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, blas_geometry, keep);
    auto instance_desc = VkAccelerationStructureInstanceKHR{};
    instance_desc.transform.matrix[0][0] = instance_desc.transform.matrix[1][1] = instance_desc.transform.matrix[2][2] = 1.0f;
    instance_desc.mask = 0xff;
    instance_desc.accelerationStructureReference = blas;
    auto const instances = make_buffer(sizeof(instance_desc), input, &instance_desc);
    auto tlas_geometry = VkAccelerationStructureGeometryKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                                                            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR};
    tlas_geometry.geometry.instances = VkAccelerationStructureGeometryInstancesDataKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
        .data = {.deviceAddress = instances.address}};
    auto const tlas = build(queue, pool, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tlas_geometry, keep);

    // the bindings SGL's modules declare: set 0 binding 1, the result; set 3 binding 22, the top level's address
    auto const all = VkShaderStageFlags(VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR
                                        | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR);
    auto const result_binding = VkDescriptorSetLayoutBinding{
        .binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = all};
    auto const address_binding = VkDescriptorSetLayoutBinding{
        .binding = 22, .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .descriptorCount = 1, .stageFlags = all};
    VkDescriptorSetLayout layouts[4] = {};
    for (int s = 0; s < 4; ++s)
    {
        auto const* const binding = s == 0 ? &result_binding : s == 3 ? &address_binding : nullptr;
        auto const info = VkDescriptorSetLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                          .bindingCount = binding ? 1u : 0u,
                                                          .pBindings = binding};
        CHECK_VK(vkCreateDescriptorSetLayout(g_device, &info, nullptr, &layouts[s]));
    }
    auto const layout_info = VkPipelineLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                        .setLayoutCount = 4,
                                                        .pSetLayouts = layouts};
    auto layout = VkPipelineLayout(VK_NULL_HANDLE);
    CHECK_VK(vkCreatePipelineLayout(g_device, &layout_info, nullptr, &layout));

    auto const result = make_buffer(count * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    uint32_t addresses[32] = {};
    addresses[0] = uint32_t(tlas);
    addresses[1] = uint32_t(tlas >> 32);
    auto const address_buffer = make_buffer(sizeof(addresses), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, addresses);
    VkDescriptorPoolSize const pool_sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1}};
    auto const dpool_info = VkDescriptorPoolCreateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                                       .maxSets = 4,
                                                       .poolSizeCount = 2,
                                                       .pPoolSizes = pool_sizes};
    auto dpool = VkDescriptorPool(VK_NULL_HANDLE);
    CHECK_VK(vkCreateDescriptorPool(g_device, &dpool_info, nullptr, &dpool));
    VkDescriptorSet sets[4] = {};
    auto const set_info = VkDescriptorSetAllocateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
                                                      .descriptorPool = dpool,
                                                      .descriptorSetCount = 4,
                                                      .pSetLayouts = layouts};
    CHECK_VK(vkAllocateDescriptorSets(g_device, &set_info, sets));
    auto const result_info = VkDescriptorBufferInfo{result.buffer, 0, VK_WHOLE_SIZE};
    auto const address_info = VkDescriptorBufferInfo{address_buffer.buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet const writes[] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[0], .dstBinding = 1, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .pBufferInfo = &result_info},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = sets[3], .dstBinding = 22, .descriptorCount = 1,
         .descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, .pBufferInfo = &address_info},
    };
    vkUpdateDescriptorSets(g_device, 2, writes, 0, nullptr);

    // the pipeline: the raygen, a miss per ray type, a triangle hit group per ray type
    std::vector<module_t> modules;
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    auto const add_stage = [&](std::string const& path, VkShaderStageFlagBits stage) -> uint32_t {
        if (path == "-")
            return VK_SHADER_UNUSED_KHR;
        modules.push_back(read_module(path));
        stages.push_back({.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                          .stage = stage,
                          .module = make_shader(modules.back())});
        return uint32_t(stages.size() - 1);
    };
    std::vector<VkRayTracingShaderGroupCreateInfoKHR> groups;
    auto const general = [](uint32_t s) {
        return VkRayTracingShaderGroupCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                                                    .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR,
                                                    .generalShader = s,
                                                    .closestHitShader = VK_SHADER_UNUSED_KHR,
                                                    .anyHitShader = VK_SHADER_UNUSED_KHR,
                                                    .intersectionShader = VK_SHADER_UNUSED_KHR};
    };
    groups.push_back(general(add_stage(raygen, VK_SHADER_STAGE_RAYGEN_BIT_KHR)));
    for (auto const& m : misses)
        groups.push_back(general(add_stage(m, VK_SHADER_STAGE_MISS_BIT_KHR)));
    for (auto const& [closest, any] : hits)
        groups.push_back({.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                          .type = VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR,
                          .generalShader = VK_SHADER_UNUSED_KHR,
                          .closestHitShader = add_stage(closest, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR),
                          .anyHitShader = add_stage(any, VK_SHADER_STAGE_ANY_HIT_BIT_KHR),
                          .intersectionShader = VK_SHADER_UNUSED_KHR});
    for (size_t s = 0; s < stages.size(); ++s)
        stages[s].pName = modules[s].entry.c_str();
    auto const rt_info = VkRayTracingPipelineCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
                                                           .stageCount = uint32_t(stages.size()),
                                                           .pStages = stages.data(),
                                                           .groupCount = uint32_t(groups.size()),
                                                           .pGroups = groups.data(),
                                                           .maxPipelineRayRecursionDepth = 1,
                                                           .layout = layout};
    auto pipeline = VkPipeline(VK_NULL_HANDLE);
    CHECK_VK(p_create_rt(g_device, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &rt_info, nullptr, &pipeline));

    // the shader binding table: each region at the base alignment, each record at the handle alignment
    auto const handle = rt_properties.shaderGroupHandleSize;
    auto const stride = align_up(handle, rt_properties.shaderGroupHandleAlignment);
    auto const base = VkDeviceSize(rt_properties.shaderGroupBaseAlignment);
    auto handles = std::vector<uint8_t>(groups.size() * handle);
    CHECK_VK(p_handles(g_device, pipeline, 0, uint32_t(groups.size()), handles.size(), handles.data()));
    auto const raygen_size = align_up(stride, base);
    auto const miss_size = align_up(stride * misses.size(), base);
    auto const hit_size = align_up(stride * hits.size(), base);
    auto const table = make_buffer(raygen_size + miss_size + hit_size + base, VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR);
    auto const table_base = align_up(table.address, base);
    auto* const bytes = static_cast<uint8_t*>(table.mapped) + (table_base - table.address);
    std::memcpy(bytes, handles.data(), handle);
    for (size_t m = 0; m < misses.size(); ++m)
        std::memcpy(bytes + raygen_size + m * stride, handles.data() + (1 + m) * handle, handle);
    for (size_t h = 0; h < hits.size(); ++h)
        std::memcpy(bytes + raygen_size + miss_size + h * stride, handles.data() + (1 + misses.size() + h) * handle, handle);
    auto const raygen_region = VkStridedDeviceAddressRegionKHR{table_base, raygen_size, raygen_size};
    auto const miss_region = VkStridedDeviceAddressRegionKHR{table_base + raygen_size, stride, stride * misses.size()};
    auto const hit_region = VkStridedDeviceAddressRegionKHR{table_base + raygen_size + miss_size, stride, stride * hits.size()};
    auto const callable_region = VkStridedDeviceAddressRegionKHR{};

    submit(queue, pool, [&](VkCommandBuffer cmd) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, layout, 0, 4, sets, 0, nullptr);
        p_trace(cmd, &raygen_region, &miss_region, &hit_region, &callable_region, count, 1, 1);
        barrier(cmd);
    });

    auto const* const seen = static_cast<int const*>(result.mapped);
    std::printf("values {%d, %d, %d, %d} | %s | %s %s\n", seen[0], seen[1], seen[2], seen[3], properties.deviceName,
                driver.driverName, driver.driverInfo);
    if (expect == INT32_MIN)
        return 0;
    for (uint32_t i = 0; i < count; ++i)
        if (seen[i] != expect)
            return 1;
    return 0;
}

// Replays one dispatch of shaped-viewer's path tracer from what was dumped of it: its modules, its bindings' layout,
// the bytes of its buffers and the one instance of its scene, bound through one descriptor buffer as shaped-graphics binds it.
//
// usage: repro.exe <dispatch dir> [--device <substring> | --device-index <n>]
// The directory holds p1_s0..s5.spv (raygen, two misses, closest hit, any-hit, shadow any-hit), layout.txt (set binding type count name),
// frame.bin, background.bin, instances.bin, slot0..3 pools, and scene.txt (the instance: base_vertex first_index triangles opaque transform[12]).
// Prints the image's mean; exits 0 when it is above 0.05, 1 when not, 2 when the launch could not run.

#define _CRT_SECURE_NO_WARNINGS
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>


#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#define CHECK_VK(expr)                                                                   \
    do                                                                                   \
    {                                                                                    \
        if (VkResult r_ = (expr); r_ != VK_SUCCESS)                                      \
        {                                                                                \
            std::printf("FAILED: %s returned %d (line %d)\n", #expr, int(r_), __LINE__); \
            std::exit(2);                                                                \
        }                                                                                \
    } while (0)

namespace
{
constexpr uint32_t width = 8;
constexpr uint32_t height = 8;
constexpr uint32_t no_offset = 0xffffffffu;

VkDevice g_device = VK_NULL_HANDLE;
VkPhysicalDeviceMemoryProperties g_memory = {};

#define FN(name) PFN_##name p_##name = nullptr
FN(vkGetAccelerationStructureBuildSizesKHR);
FN(vkCreateAccelerationStructureKHR);
FN(vkCmdBuildAccelerationStructuresKHR);
FN(vkGetAccelerationStructureDeviceAddressKHR);
FN(vkCreateRayTracingPipelinesKHR);
FN(vkGetRayTracingShaderGroupHandlesKHR);
FN(vkCmdTraceRaysKHR);
FN(vkGetDescriptorSetLayoutSizeEXT);
FN(vkGetDescriptorSetLayoutBindingOffsetEXT);
FN(vkGetDescriptorEXT);
FN(vkCmdBindDescriptorBuffersEXT);
FN(vkCmdSetDescriptorBufferOffsetsEXT);
#undef FN

struct buffer_t
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void* mapped = nullptr;
    VkDeviceAddress address = 0;
    VkDeviceSize size = 0;
};
std::vector<buffer_t> g_keep;

/// A host-visible, coherent buffer with a device address, zeroed or filled with `data`.
buffer_t make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, void const* data = nullptr, VkDeviceSize data_size = 0)
{
    auto out = buffer_t{.size = size};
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
    std::memset(out.mapped, 0, size_t(size));
    if (data != nullptr)
        std::memcpy(out.mapped, data, size_t(data_size ? data_size : size));
    auto const address = VkBufferDeviceAddressInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = out.buffer};
    out.address = vkGetBufferDeviceAddress(g_device, &address);
    g_keep.push_back(out);
    return out;
}

std::vector<uint32_t> read_spirv(std::string const& path)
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
    auto words = std::vector<uint32_t>(size_t(size) / 4);
    std::fread(words.data(), 4, words.size(), f);
    std::fclose(f);
    return words;
}

/// The name of the module's first entry point.
std::string entry_of(std::vector<uint32_t> const& words)
{
    for (size_t i = 5; i < words.size();)
    {
        auto const length = words[i] >> 16;
        if ((words[i] & 0xffff) == 15)
            return reinterpret_cast<char const*>(&words[i + 3]);
        i += length == 0 ? 1 : length;
    }
    return "main";
}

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

VkDeviceAddress build(VkQueue queue, VkCommandPool pool, VkAccelerationStructureTypeKHR type,
                      VkAccelerationStructureGeometryKHR const& geometry, uint32_t primitives)
{
    auto info = VkAccelerationStructureBuildGeometryInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                                                            .type = type,
                                                            .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
                                                            .geometryCount = 1,
                                                            .pGeometries = &geometry};
    auto sizes = VkAccelerationStructureBuildSizesInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    p_vkGetAccelerationStructureBuildSizesKHR(g_device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &sizes);
    auto const storage = make_buffer(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR);
    auto const scratch = make_buffer(sizes.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    auto const create = VkAccelerationStructureCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
                                                             .buffer = storage.buffer,
                                                             .size = sizes.accelerationStructureSize,
                                                             .type = type};
    auto as = VkAccelerationStructureKHR(VK_NULL_HANDLE);
    CHECK_VK(p_vkCreateAccelerationStructureKHR(g_device, &create, nullptr, &as));
    info.dstAccelerationStructure = as;
    info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress(255);
    auto const range = VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = primitives};
    auto const* const ranges = &range;
    submit(queue, pool, [&](VkCommandBuffer cmd) {
        p_vkCmdBuildAccelerationStructuresKHR(cmd, 1, &info, &ranges);
        barrier(cmd);
    });
    auto const address = VkAccelerationStructureDeviceAddressInfoKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = as};
    return p_vkGetAccelerationStructureDeviceAddressKHR(g_device, &address);
}

VkDeviceSize align_up(VkDeviceSize v, VkDeviceSize a)
{
    return (v + a - 1) / a * a;
}


struct layout_entry
{
    uint32_t set, binding;
    std::string type;
    uint32_t count;
    std::string name;
};

std::vector<uint8_t> read_file(std::string const& path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        std::printf("FAILED: cannot open %s\n", path.c_str());
        std::exit(2);
    }
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

VkDescriptorType descriptor_type_of(std::string const& t)
{
    if (t == "storage_buffer")
        return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    if (t == "uniform_buffer")
        return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    if (t == "storage_image")
        return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    if (t == "sampled_image")
        return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
    if (t == "sampler")
        return VK_DESCRIPTOR_TYPE_SAMPLER;
    if (t == "acceleration_structure")
        return VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR;
    std::printf("FAILED: unknown descriptor type %s\n", t.c_str());
    std::exit(2);
}
} // namespace

int main(int argc, char** argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::string dir;
    char const* wanted = nullptr;
    auto index = -1;
    for (int i = 1; i < argc; ++i)
    {
        auto const a = std::string(argv[i]);
        if (a == "--device" && i + 1 < argc)
            wanted = argv[++i];
        else if (a == "--device-index" && i + 1 < argc)
            index = std::atoi(argv[++i]);
        else
            dir = a;
    }
    if (dir.empty())
    {
        std::printf("usage: repro.exe <dispatch dir> [--device <substring> | --device-index <n>]\n");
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
    for (size_t d = 0; d < physicals.size(); ++d)
    {
        auto const p = physicals[d];
        auto props = VkPhysicalDeviceProperties{};
        vkGetPhysicalDeviceProperties(p, &props);
        if (index >= 0            ? int(d) == index
            : wanted == nullptr ? props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU
                                : std::strstr(props.deviceName, wanted) != nullptr)
        {
            physical = p;
            break;
        }
    }
    if (physical == VK_NULL_HANDLE)
        return 3;
    auto db_props = VkPhysicalDeviceDescriptorBufferPropertiesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
    auto rt_props = VkPhysicalDeviceRayTracingPipelinePropertiesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR, .pNext = &db_props};
    auto driver = VkPhysicalDeviceDriverProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES,
                                                   .pNext = &rt_props};
    auto props2 = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &props2);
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
    auto robustness2 = VkPhysicalDeviceRobustness2FeaturesEXT{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
                                                             .nullDescriptor = VK_TRUE};
    auto descriptor_buffer = VkPhysicalDeviceDescriptorBufferFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT, .pNext = &robustness2, .descriptorBuffer = VK_TRUE};
    auto rt_features = VkPhysicalDeviceRayTracingPipelineFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR, .pNext = &descriptor_buffer,
        .rayTracingPipeline = VK_TRUE};
    auto as_features = VkPhysicalDeviceAccelerationStructureFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &rt_features,
        .accelerationStructure = VK_TRUE};
    auto vk13 = VkPhysicalDeviceVulkan13Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                 .pNext = &as_features, .maintenance4 = VK_TRUE};
    auto vk12 = VkPhysicalDeviceVulkan12Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                 .pNext = &vk13,
                                                 .shaderSampledImageArrayNonUniformIndexing = VK_TRUE,
                                                 .shaderStorageBufferArrayNonUniformIndexing = VK_TRUE,
                                                 .runtimeDescriptorArray = VK_TRUE,
                                                 .bufferDeviceAddress = VK_TRUE};
    auto features = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &vk12};
    features.features.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    features.features.shaderStorageImageReadWithoutFormat = VK_TRUE;
    auto const priority = 1.0f;
    auto const queue_info = VkDeviceQueueCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                                    .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority};
    char const* const extensions[] = {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
                                      VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME,
                                      VK_EXT_ROBUSTNESS_2_EXTENSION_NAME};
    auto const device_info = VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                                .pNext = &features,
                                                .queueCreateInfoCount = 1,
                                                .pQueueCreateInfos = &queue_info,
                                                .enabledExtensionCount = uint32_t(std::size(extensions)),
                                                .ppEnabledExtensionNames = extensions};
    CHECK_VK(vkCreateDevice(physical, &device_info, nullptr, &g_device));
    auto queue = VkQueue(VK_NULL_HANDLE);
    vkGetDeviceQueue(g_device, family, 0, &queue);
#define LOAD(name) p_##name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(g_device, #name))
    LOAD(vkGetAccelerationStructureBuildSizesKHR);
    LOAD(vkCreateAccelerationStructureKHR);
    LOAD(vkCmdBuildAccelerationStructuresKHR);
    LOAD(vkGetAccelerationStructureDeviceAddressKHR);
    LOAD(vkCreateRayTracingPipelinesKHR);
    LOAD(vkGetRayTracingShaderGroupHandlesKHR);
    LOAD(vkCmdTraceRaysKHR);
    LOAD(vkGetDescriptorSetLayoutSizeEXT);
    LOAD(vkGetDescriptorSetLayoutBindingOffsetEXT);
    LOAD(vkGetDescriptorEXT);
    LOAD(vkCmdBindDescriptorBuffersEXT);
    LOAD(vkCmdSetDescriptorBufferOffsetsEXT);
#undef LOAD
    auto const pool_info = VkCommandPoolCreateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family};
    auto pool = VkCommandPool(VK_NULL_HANDLE);
    CHECK_VK(vkCreateCommandPool(g_device, &pool_info, nullptr, &pool));

    // the buffers, as dumped; each storage buffer also a build input, so the pools feed the BLAS too
    auto const usage = VkBufferUsageFlags(VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                          | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR);
    auto const load = [&](char const* name) {
        auto const bytes = read_file(dir + "/" + name);
        return make_buffer(bytes.size(), usage, bytes.data());
    };
    auto const frame = load("frame.bin");
    auto const background = load("background.bin");
    auto const instances_table = load("instances.bin");
    buffer_t const slots[4] = {load("slot0_vertices.bin"), load("slot1_indices.bin"), load("slot2_attributes.bin"),
                               load("slot3_params.bin")};

    // the scene: one instance of the dumped mesh, its positions and indices out of the pools
    std::ifstream scene_file(dir + "/scene.txt");
    uint32_t base_vertex = 0, first_index = 0, triangles = 0, opaque = 0;
    float transform[12] = {};
    scene_file >> base_vertex >> first_index >> triangles >> opaque;
    for (auto& t : transform)
        scene_file >> t;
    auto blas_geometry = VkAccelerationStructureGeometryKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                                                            .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
                                                            .flags = opaque ? VK_GEOMETRY_OPAQUE_BIT_KHR : VkGeometryFlagsKHR(0)};
    blas_geometry.geometry.triangles = VkAccelerationStructureGeometryTrianglesDataKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
        .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
        .vertexData = {.deviceAddress = slots[0].address + VkDeviceAddress(base_vertex) * 12},
        .vertexStride = 12,
        .maxVertex = 65535,
        .indexType = VK_INDEX_TYPE_UINT32,
        .indexData = {.deviceAddress = slots[1].address + VkDeviceAddress(first_index) * 4}};
    auto const blas = build(queue, pool, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, blas_geometry, triangles);
    auto instance_desc = VkAccelerationStructureInstanceKHR{};
    std::memcpy(&instance_desc.transform, transform, sizeof(transform));
    instance_desc.mask = 0xff;
    instance_desc.flags = opaque ? 0 : VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR;
    instance_desc.accelerationStructureReference = blas;
    auto const instance_buffer = make_buffer(sizeof(instance_desc), usage, &instance_desc);
    auto tlas_geometry = VkAccelerationStructureGeometryKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
                                                            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR};
    tlas_geometry.geometry.instances = VkAccelerationStructureGeometryInstancesDataKHR{
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
        .data = {.deviceAddress = instance_buffer.address}};
    auto const tlas = build(queue, pool, VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, tlas_geometry, 1);
    uint32_t addresses[32] = {uint32_t(tlas), uint32_t(tlas >> 32)};
    auto const address_buffer = make_buffer(sizeof(addresses), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, addresses);

    // the output, a 48 x 48 storage image
    constexpr uint32_t size = 48;
    auto const image_info = VkImageCreateInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                              .imageType = VK_IMAGE_TYPE_2D,
                                              .format = VK_FORMAT_R32G32B32A32_SFLOAT,
                                              .extent = {size, size, 1},
                                              .mipLevels = 1,
                                              .arrayLayers = 1,
                                              .samples = VK_SAMPLE_COUNT_1_BIT,
                                              .tiling = VK_IMAGE_TILING_OPTIMAL,
                                              .usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    auto image = VkImage(VK_NULL_HANDLE);
    CHECK_VK(vkCreateImage(g_device, &image_info, nullptr, &image));
    auto image_req = VkMemoryRequirements{};
    vkGetImageMemoryRequirements(g_device, image, &image_req);
    auto image_type = UINT32_MAX;
    for (uint32_t i = 0; i < g_memory.memoryTypeCount; ++i)
        if (image_req.memoryTypeBits & (1u << i))
        {
            image_type = i;
            break;
        }
    auto const image_alloc = VkMemoryAllocateInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                                                  .allocationSize = image_req.size, .memoryTypeIndex = image_type};
    auto image_memory = VkDeviceMemory(VK_NULL_HANDLE);
    CHECK_VK(vkAllocateMemory(g_device, &image_alloc, nullptr, &image_memory));
    CHECK_VK(vkBindImageMemory(g_device, image, image_memory, 0));
    auto const view_info = VkImageViewCreateInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                                 .image = image,
                                                 .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                                 .format = VK_FORMAT_R32G32B32A32_SFLOAT,
                                                 .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    auto view = VkImageView(VK_NULL_HANDLE);
    CHECK_VK(vkCreateImageView(g_device, &view_info, nullptr, &view));
    auto const readback = make_buffer(size * size * 16, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    auto const sampler_info = VkSamplerCreateInfo{.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
                                                  .magFilter = VK_FILTER_LINEAR, .minFilter = VK_FILTER_LINEAR};
    auto sampler = VkSampler(VK_NULL_HANDLE);
    CHECK_VK(vkCreateSampler(g_device, &sampler_info, nullptr, &sampler));

    // the layouts, from layout.txt
    auto entries = std::vector<layout_entry>();
    {
        std::ifstream f(dir + "/layout.txt");
        std::string line;
        while (std::getline(f, line))
        {
            std::istringstream in(line);
            auto e = layout_entry{};
            if (in >> e.set >> e.binding >> e.type >> e.count >> e.name)
                entries.push_back(e);
        }
    }
    auto const all = VkShaderStageFlags(VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_MISS_BIT_KHR
                                        | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR | VK_SHADER_STAGE_ANY_HIT_BIT_KHR);
    std::vector<VkDescriptorSetLayoutBinding> set_bindings[4];
    for (auto const& e : entries)
        set_bindings[e.set].push_back({e.binding, descriptor_type_of(e.type), e.count, all, nullptr});
    VkDescriptorSetLayout layouts[4] = {};
    VkDeviceSize set_sizes[4] = {};
    for (int s = 0; s < 4; ++s)
    {
        auto const info = VkDescriptorSetLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                          .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                          .bindingCount = uint32_t(set_bindings[s].size()),
                                                          .pBindings = set_bindings[s].data()};
        CHECK_VK(vkCreateDescriptorSetLayout(g_device, &info, nullptr, &layouts[s]));
        p_vkGetDescriptorSetLayoutSizeEXT(g_device, layouts[s], &set_sizes[s]);
    }
    auto const layout_info = VkPipelineLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                        .setLayoutCount = 4, .pSetLayouts = layouts};
    auto layout = VkPipelineLayout(VK_NULL_HANDLE);
    CHECK_VK(vkCreatePipelineLayout(g_device, &layout_info, nullptr, &layout));

    // the descriptors: each binding its dumped resource, or a null one
    VkDeviceSize set_offsets[4] = {};
    auto heap_size = VkDeviceSize(0);
    for (int s = 0; s < 4; ++s)
    {
        set_offsets[s] = heap_size;
        heap_size = align_up(heap_size + std::max<VkDeviceSize>(set_sizes[s], 1), db_props.descriptorBufferOffsetAlignment);
    }
    auto const heap = make_buffer(heap_size, VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT
                                                 | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT);
    auto* const heap_bytes = static_cast<uint8_t*>(heap.mapped);
    auto const size_of = [&](VkDescriptorType t) -> size_t {
        switch (t)
        {
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: return db_props.storageBufferDescriptorSize;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: return db_props.uniformBufferDescriptorSize;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: return db_props.storageImageDescriptorSize;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: return db_props.sampledImageDescriptorSize;
        case VK_DESCRIPTOR_TYPE_SAMPLER: return db_props.samplerDescriptorSize;
        default: return db_props.accelerationStructureDescriptorSize;
        }
    };
    auto const address_of = [](buffer_t const& b) {
        return VkDescriptorAddressInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT, .address = b.address,
                                          .range = b.size};
    };
    auto const image_descriptor = VkDescriptorImageInfo{.imageView = view, .imageLayout = VK_IMAGE_LAYOUT_GENERAL};
    for (auto const& e : entries)
    {
        auto const type = descriptor_type_of(e.type);
        auto offset = VkDeviceSize(0);
        p_vkGetDescriptorSetLayoutBindingOffsetEXT(g_device, layouts[e.set], e.binding, &offset);
        for (uint32_t i = 0; i < e.count; ++i)
        {
            auto info = VkDescriptorGetInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = type};
            auto address = VkDescriptorAddressInfoEXT{};
            buffer_t const* source = nullptr;
            if (e.name == "%traced_frame_0")
                source = &frame;
            else if (e.name == "%traced_instances_0")
                source = &instances_table;
            else if (e.name == "%traced_background_0")
                source = &background;
            else if (e.name == "%sg_acceleration_addresses")
                source = &address_buffer;
            else if (e.name == "%bindless_buffers_0" && i < 4)
                source = &slots[i];
            if (source != nullptr)
            {
                address = address_of(*source);
                info.data.pStorageBuffer = &address; // a union: the same pointer serves a uniform buffer
            }
            else if (e.name == "%traced_output")
                info.data.pStorageImage = &image_descriptor;
            else if (type == VK_DESCRIPTOR_TYPE_SAMPLER)
                info.data.pSampler = &sampler;
            else
                info.data.pStorageBuffer = nullptr; // a null descriptor, whatever its type
            p_vkGetDescriptorEXT(g_device, &info, size_of(type), heap_bytes + set_offsets[e.set] + offset + i * size_of(type));
        }
    }

    // the pipeline: the raygen, the misses of ray types 0 and 1, then a hit group per ray type
    std::vector<std::string> entry_names(6);
    VkPipelineShaderStageCreateInfo stages[6] = {};
    VkShaderStageFlagBits const kinds[] = {VK_SHADER_STAGE_RAYGEN_BIT_KHR, VK_SHADER_STAGE_MISS_BIT_KHR,
                                           VK_SHADER_STAGE_MISS_BIT_KHR, VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR,
                                           VK_SHADER_STAGE_ANY_HIT_BIT_KHR, VK_SHADER_STAGE_ANY_HIT_BIT_KHR};
    for (int s = 0; s < 6; ++s)
    {
        auto const words = read_spirv(dir + "/p1_s" + std::to_string(s) + ".spv");
        entry_names[s] = entry_of(words);
        auto const info = VkShaderModuleCreateInfo{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                                   .codeSize = words.size() * 4, .pCode = words.data()};
        auto module = VkShaderModule(VK_NULL_HANDLE);
        CHECK_VK(vkCreateShaderModule(g_device, &info, nullptr, &module));
        stages[s] = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = kinds[s], .module = module,
                     .pName = entry_names[s].c_str()};
    }
    auto const group = [](VkRayTracingShaderGroupTypeKHR type, uint32_t general, uint32_t closest, uint32_t any) {
        return VkRayTracingShaderGroupCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_RAY_TRACING_SHADER_GROUP_CREATE_INFO_KHR,
                                                    .type = type, .generalShader = general, .closestHitShader = closest,
                                                    .anyHitShader = any, .intersectionShader = VK_SHADER_UNUSED_KHR};
    };
    auto const u = VK_SHADER_UNUSED_KHR;
    VkRayTracingShaderGroupCreateInfoKHR const groups[] = {
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, 0, u, u),
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, 1, u, u),
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_GENERAL_KHR, 2, u, u),
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR, u, 3, 4),
        group(VK_RAY_TRACING_SHADER_GROUP_TYPE_TRIANGLES_HIT_GROUP_KHR, u, u, 5),
    };
    auto const rt_info = VkRayTracingPipelineCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_RAY_TRACING_PIPELINE_CREATE_INFO_KHR,
                                                           .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                           .stageCount = 6, .pStages = stages,
                                                           .groupCount = 5, .pGroups = groups,
                                                           .maxPipelineRayRecursionDepth = 2, .layout = layout};
    auto pipeline = VkPipeline(VK_NULL_HANDLE);
    CHECK_VK(p_vkCreateRayTracingPipelinesKHR(g_device, VK_NULL_HANDLE, VK_NULL_HANDLE, 1, &rt_info, nullptr, &pipeline));
    auto const handle = rt_props.shaderGroupHandleSize;
    auto const stride = align_up(handle, rt_props.shaderGroupHandleAlignment);
    auto const base = VkDeviceSize(rt_props.shaderGroupBaseAlignment);
    auto handles = std::vector<uint8_t>(5 * handle);
    CHECK_VK(p_vkGetRayTracingShaderGroupHandlesKHR(g_device, pipeline, 0, 5, handles.size(), handles.data()));
    auto const region = align_up(2 * stride, base);
    auto const table = make_buffer(3 * region + base, VK_BUFFER_USAGE_SHADER_BINDING_TABLE_BIT_KHR);
    auto const table_base = align_up(table.address, base);
    auto* const bytes = static_cast<uint8_t*>(table.mapped) + (table_base - table.address);
    std::memcpy(bytes, handles.data(), handle);
    for (int k = 0; k < 2; ++k)
    {
        std::memcpy(bytes + region + k * stride, handles.data() + (1 + k) * handle, handle);
        std::memcpy(bytes + 2 * region + k * stride, handles.data() + (3 + k) * handle, handle);
    }
    auto const raygen_region = VkStridedDeviceAddressRegionKHR{table_base, region, region};
    auto const miss_region = VkStridedDeviceAddressRegionKHR{table_base + region, stride, 2 * stride};
    auto const hit_region = VkStridedDeviceAddressRegionKHR{table_base + 2 * region, stride, 2 * stride};
    auto const callable_region = VkStridedDeviceAddressRegionKHR{};

    submit(queue, pool, [&](VkCommandBuffer cmd) {
        auto to_general = VkImageMemoryBarrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                               .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
                                               .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                               .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                               .image = image,
                                               .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0,
                             nullptr, 1, &to_general);
        auto const clear = VkClearColorValue{.float32 = {0.5f, 0.5f, 0.5f, 0.5f}};
        auto const range = VkImageSubresourceRange{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_GENERAL, &clear, 1, &range);
        barrier(cmd);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, pipeline);
        auto const binding = VkDescriptorBufferBindingInfoEXT{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT, .address = heap.address,
            .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT};
        p_vkCmdBindDescriptorBuffersEXT(cmd, 1, &binding);
        uint32_t const buffer_indices[4] = {0, 0, 0, 0};
        p_vkCmdSetDescriptorBufferOffsetsEXT(cmd, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, layout, 0, 4, buffer_indices, set_offsets);
        p_vkCmdTraceRaysKHR(cmd, &raygen_region, &miss_region, &hit_region, &callable_region, size, size, 1);
        barrier(cmd);
        auto const copy = VkBufferImageCopy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {size, size, 1}};
        vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1, &copy);
        barrier(cmd);
    });
    auto const* const px = static_cast<float const*>(readback.mapped);
    auto sum = 0.0;
    for (uint32_t i = 0; i < size * size; ++i)
        sum += (px[4 * i] + px[4 * i + 1] + px[4 * i + 2]) / 3.0;
    auto const mean = sum / (size * size);
    std::printf("%s | %s %s | mean %.6f\n", props2.properties.deviceName, driver.driverName, driver.driverInfo, mean);
    return mean > 0.05 ? 0 : 1;
}

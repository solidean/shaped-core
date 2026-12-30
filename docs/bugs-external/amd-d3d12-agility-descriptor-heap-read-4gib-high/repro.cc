// One process, one GPU, two APIs: D3D12 contexts compute, draw and trace through shader-visible descriptor heaps.
// Meanwhile two Vulkan devices on the same adapter allocate and free buffers, and compute, draw and trace through descriptor buffers.
// Built to catch shaped-graphics' fault: on the Agility SDK, with Vulkan in the process, a D3D12 heap read lands 4 GiB high.
// It does NOT reproduce it yet; see readme.md.
//
//   repro.exe [--adapter "Radeon(TM) Graphics"] [--seconds 60] [--agility <dir holding D3D12Core.dll>]
//             [--agility-version 620] [--no-vulkan] [--one-context] [--one-heap] [--plain-buffers] [--dxbc]
//             [--no-raster] [--no-ray-queries] [--no-vk-raster] [--no-vk-ray-queries] [--one-vk-context]
//             [--churn N] [--churn-iterations 3] [--no-sampler-heap] [--no-copy-queues]
//
// --churn adds N threads that each create a whole context, run it a few iterations and destroy it, over and over.
// Every context carries a shader-visible sampler heap and two copy queues, as sg's do, unless switched off.
//
// Reads cs.dxil, vs.dxil, ps.dxil, rq.dxil, add.spv, draw-vert.spv, draw-frag.spv and rq-comp.spv from the working directory.
// Exit 1: a D3D12 device removal, wrong values on either API, a Vulkan round that does not finish, or a Vulkan buffer inside a live D3D12 range.
// Exit 0: none of these in the time given; 2: setup failed.

#define _CRT_SECURE_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "dxguid.lib")

using Microsoft::WRL::ComPtr;

namespace
{
std::atomic<bool> g_stop = false;
std::atomic<bool> g_found = false;
bool g_descriptor_buffers = true;
bool g_cycle_heaps = true;
char const* g_agility = nullptr; // the directory holding D3D12Core.dll, or null for the system runtime
UINT g_agility_version = 620;
char const* g_spv_path = "add.spv";
int g_contexts = 2;
bool g_dxbc = false;
bool g_raster = true;
bool g_ray_queries = true;
bool g_sampler_heap = true;
bool g_copy_queues = true;
bool g_vk_raster = true;
bool g_vk_ray_queries = true;
int g_vk_contexts = 2;
int g_churn = 0;            // threads that create, use and destroy contexts over and over
uint64_t g_churn_iterations = 3;
std::atomic<uint64_t> g_contexts_made = 0;

struct va_range
{
    uint64_t begin = 0, end = 0;
};
std::mutex g_mutex;
std::vector<va_range> g_d3d_ranges; // the live D3D12 heaps and buffers, by GPU VA
uint64_t g_vk_binds = 0, g_vk_unbinds = 0;
std::atomic<uint64_t> g_vk_rounds = 0, g_vk_allocs = 0, g_vk_alloc_fails = 0, g_vk_draws = 0, g_vk_traces = 0;

bool overlaps(va_range a, va_range b) { return a.begin < b.end && b.begin < a.end; }

std::wstring widen(char const* s)
{
    std::wstring w;
    for (; *s; ++s)
        w += wchar_t(*s);
    return w;
}

// ---------------------------------------------------------------------------------------------------------------- vulkan

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT,
                                          VkDebugUtilsMessageTypeFlagsEXT type,
                                          VkDebugUtilsMessengerCallbackDataEXT const* data,
                                          void*)
{
    if (!(type & VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT))
        return VK_FALSE;
    for (auto const* p = static_cast<VkBaseInStructure const*>(data->pNext); p; p = p->pNext)
    {
        if (p->sType != VK_STRUCTURE_TYPE_DEVICE_ADDRESS_BINDING_CALLBACK_DATA_EXT)
            continue;
        auto const* b = reinterpret_cast<VkDeviceAddressBindingCallbackDataEXT const*>(p);
        auto const r = va_range{b->baseAddress, b->baseAddress + b->size};
        bool const bind = b->bindingType == VK_DEVICE_ADDRESS_BINDING_TYPE_BIND_EXT;
        std::lock_guard lock(g_mutex);
        (bind ? g_vk_binds : g_vk_unbinds)++;
        for (auto const& d : g_d3d_ranges)
            if (overlaps(r, d))
            {
                std::printf("OVERLAP: vulkan %s [0x%llX, 0x%llX) inside live D3D12 [0x%llX, 0x%llX)\n", bind ? "binds" : "unbinds",
                            (unsigned long long)r.begin, (unsigned long long)r.end, (unsigned long long)d.begin,
                            (unsigned long long)d.end);
                std::fflush(stdout);
                g_found = true;
            }
    }
    return VK_FALSE;
}

int vulkan_main(char const* adapter, std::string& vk_name)
{
    auto const app = VkApplicationInfo{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    char const* inst_ext[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    auto const ici = VkInstanceCreateInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                          .pApplicationInfo = &app,
                                          .enabledExtensionCount = 1,
                                          .ppEnabledExtensionNames = inst_ext};
    VkInstance instance;
    if (vkCreateInstance(&ici, nullptr, &instance) != VK_SUCCESS)
        return 2;

    auto const mci = VkDebugUtilsMessengerCreateInfoEXT{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT
                         | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_DEVICE_ADDRESS_BINDING_BIT_EXT,
        .pfnUserCallback = on_message};
    auto const create_messenger
        = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
    VkDebugUtilsMessengerEXT messenger;
    create_messenger(instance, &mci, nullptr, &messenger);

    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    VkPhysicalDevice phys = VK_NULL_HANDLE;
    for (auto d : devices)
    {
        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(d, &p);
        if (std::strstr(p.deviceName, adapter))
        {
            phys = d;
            vk_name = p.deviceName;
            break;
        }
    }
    if (!phys)
        return 2;

    // Ray queries where the device has them, as sg's vulkan contexts trace.
    uint32_t ext_count = 0;
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, nullptr);
    std::vector<VkExtensionProperties> exts(ext_count);
    vkEnumerateDeviceExtensionProperties(phys, nullptr, &ext_count, exts.data());
    auto const has = [&](char const* name)
    { return std::any_of(exts.begin(), exts.end(), [&](VkExtensionProperties const& e) { return !std::strcmp(e.extensionName, name); }); };
    bool const ray_queries = g_vk_ray_queries && has(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) && has(VK_KHR_RAY_QUERY_EXTENSION_NAME)
                          && has(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME);

    auto report = VkPhysicalDeviceAddressBindingReportFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT, .reportAddressBinding = VK_TRUE};
    auto rqf = VkPhysicalDeviceRayQueryFeaturesKHR{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR, .pNext = &report, .rayQuery = VK_TRUE};
    auto asf = VkPhysicalDeviceAccelerationStructureFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, .pNext = &rqf, .accelerationStructure = VK_TRUE};
    auto dbf = VkPhysicalDeviceDescriptorBufferFeaturesEXT{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT,
                                                           .pNext = ray_queries ? static_cast<void*>(&asf) : static_cast<void*>(&report),
                                                           .descriptorBuffer = VK_TRUE};
    auto v13 = VkPhysicalDeviceVulkan13Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .pNext = &dbf, .dynamicRendering = VK_TRUE};
    auto v12 = VkPhysicalDeviceVulkan12Features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &v13, .bufferDeviceAddress = VK_TRUE};
    float const priority = 1;
    auto const qci = VkDeviceQueueCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    std::vector<char const*> dev_ext = {VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME};
    if (ray_queries)
        dev_ext.insert(dev_ext.end(), {VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME, VK_KHR_RAY_QUERY_EXTENSION_NAME,
                                       VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME});
    auto const dci = VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                        .pNext = &v12,
                                        .queueCreateInfoCount = 1,
                                        .pQueueCreateInfos = &qci,
                                        .enabledExtensionCount = uint32_t(dev_ext.size()),
                                        .ppEnabledExtensionNames = dev_ext.data()};
    VkDevice device;
    if (vkCreateDevice(phys, &dci, nullptr, &device) != VK_SUCCESS)
        return 2;
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);

    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(phys, &mem);

    auto const pci = VkCommandPoolCreateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                             .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT};
    VkCommandPool pool;
    vkCreateCommandPool(device, &pci, nullptr, &pool);
    auto const cai = VkCommandBufferAllocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                 .commandPool = pool,
                                                 .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                 .commandBufferCount = 1};
    VkCommandBuffer cmd;
    vkAllocateCommandBuffers(device, &cai, &cmd);
    auto const fci = VkFenceCreateInfo{.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    vkCreateFence(device, &fci, nullptr, &fence);

    // A compute pipeline that reads its one storage buffer through a descriptor buffer, as sg's vulkan contexts bind.
    auto const get_descriptor = (PFN_vkGetDescriptorEXT)vkGetDeviceProcAddr(device, "vkGetDescriptorEXT");
    auto const bind_buffers = (PFN_vkCmdBindDescriptorBuffersEXT)vkGetDeviceProcAddr(device, "vkCmdBindDescriptorBuffersEXT");
    auto const set_offsets = (PFN_vkCmdSetDescriptorBufferOffsetsEXT)vkGetDeviceProcAddr(device, "vkCmdSetDescriptorBufferOffsetsEXT");
    auto dbp = VkPhysicalDeviceDescriptorBufferPropertiesEXT{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT};
    auto props2 = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &dbp};
    vkGetPhysicalDeviceProperties2(phys, &props2);

    auto const binding = VkDescriptorSetLayoutBinding{
        .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT};
    auto const slci = VkDescriptorSetLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                      .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                      .bindingCount = 1,
                                                      .pBindings = &binding};
    VkDescriptorSetLayout set_layout;
    vkCreateDescriptorSetLayout(device, &slci, nullptr, &set_layout);
    auto const plci = VkPipelineLayoutCreateInfo{
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &set_layout};
    VkPipelineLayout pipeline_layout;
    vkCreatePipelineLayout(device, &plci, nullptr, &pipeline_layout);

    auto const load_module = [&](char const* path) -> VkShaderModule
    {
        std::vector<uint32_t> code;
        if (FILE* f = std::fopen(path, "rb"))
        {
            std::fseek(f, 0, SEEK_END);
            code.resize(size_t(std::ftell(f)) / 4);
            std::fseek(f, 0, SEEK_SET);
            std::fread(code.data(), 4, code.size(), f);
            std::fclose(f);
        }
        if (code.empty())
        {
            std::printf("cannot read %s\n", path);
            return VK_NULL_HANDLE;
        }
        auto const smci = VkShaderModuleCreateInfo{
            .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = code.size() * 4, .pCode = code.data()};
        VkShaderModule m = VK_NULL_HANDLE;
        vkCreateShaderModule(device, &smci, nullptr, &m);
        return m;
    };
    VkShaderModule const module = load_module(g_spv_path);
    if (!module)
        return 2;
    auto const cpci = VkComputePipelineCreateInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = "main"},
        .layout = pipeline_layout};
    VkPipeline pipeline;
    if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpci, nullptr, &pipeline) != VK_SUCCESS)
        return 2;

    auto make = [&](VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, VkBuffer& buffer, VkDeviceMemory& memory)
    {
        auto const bci = VkBufferCreateInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT};
        vkCreateBuffer(device, &bci, nullptr, &buffer);
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(device, buffer, &req);
        uint32_t type = 0;
        for (uint32_t t = 0; t < mem.memoryTypeCount; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mem.memoryTypes[t].propertyFlags & want) == want)
            {
                type = t;
                break;
            }
        auto const flags = VkMemoryAllocateFlagsInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
        auto const mai = VkMemoryAllocateInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags, .allocationSize = req.size, .memoryTypeIndex = type};
        vkAllocateMemory(device, &mai, nullptr, &memory);
        vkBindBufferMemory(device, buffer, memory, 0);
        auto const bdai = VkBufferDeviceAddressInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer};
        return vkGetBufferDeviceAddress(device, &bdai);
    };
    VkBuffer target;
    VkDeviceMemory target_memory;
    auto const target_address = make(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, target, target_memory);
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> owned = {{target, target_memory}};
    auto const host = VkMemoryPropertyFlags(VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    auto const make_mapped = [&](VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer& buffer, VkDeviceAddress& address)
    {
        VkDeviceMemory memory;
        address = make(size, usage, host, buffer, memory);
        owned.push_back({buffer, memory});
        void* p = nullptr;
        vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &p);
        return p;
    };
    // A compute dispatch, a draw and a trace share each round's descriptor buffer, each at an offset of its own.
    constexpr VkDeviceSize k_draw_offset = 4096, k_trace_offset = 8192;
    constexpr uint32_t k_side = 8;

    // The draw: a full-screen triangle into an 8 x 8 R32_SFLOAT image, its fragment shader reading src[7].
    VkBuffer src = VK_NULL_HANDLE, draw_back = VK_NULL_HANDLE;
    VkDeviceAddress src_address = 0, unused_address = 0;
    float const* texels = nullptr;
    VkDescriptorSetLayout draw_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout draw_layout = VK_NULL_HANDLE;
    VkPipeline draw_pipeline = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    if (g_vk_raster)
    {
        auto* values = static_cast<uint32_t*>(make_mapped(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, src, src_address));
        for (uint32_t i = 0; i < 64; ++i)
            values[i] = i;
        texels = static_cast<float const*>(make_mapped(k_side * k_side * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, draw_back, unused_address));

        auto const db = VkDescriptorSetLayoutBinding{
            .binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT};
        auto const dslci = VkDescriptorSetLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                           .bindingCount = 1,
                                                           .pBindings = &db};
        vkCreateDescriptorSetLayout(device, &dslci, nullptr, &draw_set_layout);
        auto const dplci = VkPipelineLayoutCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &draw_set_layout};
        vkCreatePipelineLayout(device, &dplci, nullptr, &draw_layout);

        VkShaderModule const vert = load_module("draw-vert.spv");
        VkShaderModule const frag = load_module("draw-frag.spv");
        if (!vert || !frag)
            return 2;
        VkPipelineShaderStageCreateInfo const stages[2] = {
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vert, .pName = "main"},
            {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = frag, .pName = "main"}};
        auto const vi = VkPipelineVertexInputStateCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        auto const ia = VkPipelineInputAssemblyStateCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
                                                               .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
        auto const viewport = VkViewport{0, 0, float(k_side), float(k_side), 0, 1};
        auto const scissor = VkRect2D{{0, 0}, {k_side, k_side}};
        auto const vp = VkPipelineViewportStateCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                                          .viewportCount = 1,
                                                          .pViewports = &viewport,
                                                          .scissorCount = 1,
                                                          .pScissors = &scissor};
        auto const rs = VkPipelineRasterizationStateCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
                                                               .polygonMode = VK_POLYGON_MODE_FILL,
                                                               .cullMode = VK_CULL_MODE_NONE,
                                                               .lineWidth = 1};
        auto const ms = VkPipelineMultisampleStateCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
                                                             .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
        auto const attachment = VkPipelineColorBlendAttachmentState{.colorWriteMask = 0xF};
        auto const cb = VkPipelineColorBlendStateCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = 1, .pAttachments = &attachment};
        VkFormat const format = VK_FORMAT_R32_SFLOAT;
        auto const rendering = VkPipelineRenderingCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = 1, .pColorAttachmentFormats = &format};
        auto const gpci = VkGraphicsPipelineCreateInfo{.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                                       .pNext = &rendering,
                                                       .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                       .stageCount = 2,
                                                       .pStages = stages,
                                                       .pVertexInputState = &vi,
                                                       .pInputAssemblyState = &ia,
                                                       .pViewportState = &vp,
                                                       .pRasterizationState = &rs,
                                                       .pMultisampleState = &ms,
                                                       .pColorBlendState = &cb,
                                                       .layout = draw_layout};
        if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gpci, nullptr, &draw_pipeline) != VK_SUCCESS)
            return 2;

        auto const ici2 = VkImageCreateInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                                            .imageType = VK_IMAGE_TYPE_2D,
                                            .format = format,
                                            .extent = {k_side, k_side, 1},
                                            .mipLevels = 1,
                                            .arrayLayers = 1,
                                            .samples = VK_SAMPLE_COUNT_1_BIT,
                                            .tiling = VK_IMAGE_TILING_OPTIMAL,
                                            .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        if (vkCreateImage(device, &ici2, nullptr, &image) != VK_SUCCESS)
            return 2;
        VkMemoryRequirements req;
        vkGetImageMemoryRequirements(device, image, &req);
        uint32_t type = 0;
        for (uint32_t t = 0; t < mem.memoryTypeCount; ++t)
            if ((req.memoryTypeBits & (1u << t)) && (mem.memoryTypes[t].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            {
                type = t;
                break;
            }
        auto const mai = VkMemoryAllocateInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type};
        vkAllocateMemory(device, &mai, nullptr, &image_memory);
        vkBindImageMemory(device, image, image_memory, 0);
        auto const ivci = VkImageViewCreateInfo{.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                                .image = image,
                                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                                .format = format,
                                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCreateImageView(device, &ivci, nullptr, &view);
    }

    // The trace: one triangle in a BLAS, one instance of it in a TLAS, traced by an inline ray query.
    VkBuffer hits = VK_NULL_HANDLE, hits_back = VK_NULL_HANDLE;
    VkDeviceAddress hits_address = 0, tlas_address = 0;
    uint32_t const* hit_values = nullptr;
    VkDescriptorSetLayout trace_set_layout = VK_NULL_HANDLE;
    VkPipelineLayout trace_layout = VK_NULL_HANDLE;
    VkPipeline trace_pipeline = VK_NULL_HANDLE;
    VkDeviceSize trace_binding_offsets[2] = {};
    VkAccelerationStructureKHR blas = VK_NULL_HANDLE, tlas = VK_NULL_HANDLE;
    auto const destroy_as = (PFN_vkDestroyAccelerationStructureKHR)vkGetDeviceProcAddr(device, "vkDestroyAccelerationStructureKHR");
    if (ray_queries)
    {
        auto const get_sizes = (PFN_vkGetAccelerationStructureBuildSizesKHR)vkGetDeviceProcAddr(device, "vkGetAccelerationStructureBuildSizesKHR");
        auto const create_as = (PFN_vkCreateAccelerationStructureKHR)vkGetDeviceProcAddr(device, "vkCreateAccelerationStructureKHR");
        auto const build = (PFN_vkCmdBuildAccelerationStructuresKHR)vkGetDeviceProcAddr(device, "vkCmdBuildAccelerationStructuresKHR");
        auto const as_address
            = (PFN_vkGetAccelerationStructureDeviceAddressKHR)vkGetDeviceProcAddr(device, "vkGetAccelerationStructureDeviceAddressKHR");
        auto const get_offset = (PFN_vkGetDescriptorSetLayoutBindingOffsetEXT)vkGetDeviceProcAddr(device, "vkGetDescriptorSetLayoutBindingOffsetEXT");

        VkBuffer hits_buffer;
        auto* zero = static_cast<uint32_t*>(make_mapped(256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, hits_buffer, hits_address));
        std::memset(zero, 0, 256);
        hits = hits_buffer;
        hit_values = static_cast<uint32_t const*>(make_mapped(256, VK_BUFFER_USAGE_TRANSFER_DST_BIT, hits_back, unused_address));

        float const triangle[9] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
        VkBuffer vertices;
        VkDeviceAddress vertices_address;
        std::memcpy(make_mapped(sizeof(triangle), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, vertices, vertices_address),
                    triangle, sizeof(triangle));

        auto const make_as = [&](VkAccelerationStructureTypeKHR type, VkAccelerationStructureBuildGeometryInfoKHR& info,
                                 VkDeviceSize& scratch_size)
        {
            uint32_t const one = 1;
            auto sizes = VkAccelerationStructureBuildSizesInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
            get_sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &one, &sizes);
            VkBuffer buffer;
            VkDeviceMemory memory;
            make(sizes.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, buffer,
                 memory);
            owned.push_back({buffer, memory});
            auto const asci = VkAccelerationStructureCreateInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
                                                                   .buffer = buffer,
                                                                   .size = sizes.accelerationStructureSize,
                                                                   .type = type};
            VkAccelerationStructureKHR as = VK_NULL_HANDLE;
            create_as(device, &asci, nullptr, &as);
            info.dstAccelerationStructure = as;
            scratch_size = std::max(scratch_size, sizes.buildScratchSize);
            return as;
        };

        auto const bottom_geometry = VkAccelerationStructureGeometryKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
            .geometry = {.triangles = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
                                       .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
                                       .vertexData = {.deviceAddress = vertices_address},
                                       .vertexStride = 12,
                                       .maxVertex = 2,
                                       .indexType = VK_INDEX_TYPE_NONE_KHR}},
            .flags = VK_GEOMETRY_OPAQUE_BIT_KHR};
        auto bottom = VkAccelerationStructureBuildGeometryInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                                                                  .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
                                                                  .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
                                                                  .geometryCount = 1,
                                                                  .pGeometries = &bottom_geometry};
        VkDeviceSize scratch_size = 0;
        blas = make_as(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, bottom, scratch_size);

        auto instance_desc = VkAccelerationStructureInstanceKHR{};
        instance_desc.transform.matrix[0][0] = instance_desc.transform.matrix[1][1] = instance_desc.transform.matrix[2][2] = 1;
        instance_desc.mask = 0xFF;
        instance_desc.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR;
        auto const blas_info = VkAccelerationStructureDeviceAddressInfoKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = blas};
        instance_desc.accelerationStructureReference = as_address(device, &blas_info);
        VkBuffer instances;
        VkDeviceAddress instances_address;
        std::memcpy(make_mapped(sizeof(instance_desc), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, instances,
                                instances_address),
                    &instance_desc, sizeof(instance_desc));
        auto const top_geometry = VkAccelerationStructureGeometryKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
            .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
            .geometry = {.instances = {.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
                                       .data = {.deviceAddress = instances_address}}}};
        auto top = VkAccelerationStructureBuildGeometryInfoKHR{.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
                                                               .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
                                                               .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
                                                               .geometryCount = 1,
                                                               .pGeometries = &top_geometry};
        tlas = make_as(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, top, scratch_size);
        auto const tlas_info = VkAccelerationStructureDeviceAddressInfoKHR{
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, .accelerationStructure = tlas};
        tlas_address = as_address(device, &tlas_info);

        VkBuffer scratch;
        VkDeviceMemory scratch_memory;
        auto const scratch_address
            = make(scratch_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, scratch, scratch_memory);
        owned.push_back({scratch, scratch_memory});
        bottom.scratchData.deviceAddress = scratch_address;
        top.scratchData.deviceAddress = scratch_address;

        auto const range = VkAccelerationStructureBuildRangeInfoKHR{.primitiveCount = 1};
        VkAccelerationStructureBuildRangeInfoKHR const* ranges[] = {&range};
        auto const begin = VkCommandBufferBeginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &begin);
        build(cmd, 1, &bottom, ranges);
        auto const built = VkMemoryBarrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                           .srcAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR,
                                           .dstAccessMask = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_ACCELERATION_STRUCTURE_WRITE_BIT_KHR};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 1,
                             &built, 0, nullptr, 0, nullptr);
        build(cmd, 1, &top, ranges);
        vkEndCommandBuffer(cmd);
        auto const submit = VkSubmitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
        vkQueueSubmit(queue, 1, &submit, fence);
        vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
        vkResetFences(device, 1, &fence);

        VkDescriptorSetLayoutBinding const tb[2] = {
            {.binding = 0, .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
            {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 1, .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}};
        auto const tslci = VkDescriptorSetLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                                           .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
                                                           .bindingCount = 2,
                                                           .pBindings = tb};
        vkCreateDescriptorSetLayout(device, &tslci, nullptr, &trace_set_layout);
        get_offset(device, trace_set_layout, 0, &trace_binding_offsets[0]);
        get_offset(device, trace_set_layout, 1, &trace_binding_offsets[1]);
        auto const tplci = VkPipelineLayoutCreateInfo{
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &trace_set_layout};
        vkCreatePipelineLayout(device, &tplci, nullptr, &trace_layout);
        VkShaderModule const rq = load_module("rq-comp.spv");
        if (!rq)
            return 2;
        auto const tpci = VkComputePipelineCreateInfo{
            .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
            .flags = VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT,
            .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = rq, .pName = "main"},
            .layout = trace_layout};
        if (vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &tpci, nullptr, &trace_pipeline) != VK_SUCCESS)
            return 2;
    }
    auto const full_barrier = [&]
    {
        auto const b = VkMemoryBarrier{.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                       .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                       .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    };
    auto const image_barrier = [&](VkImageLayout from, VkImageLayout to)
    {
        auto const b = VkImageMemoryBarrier{.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                                            .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
                                            .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT,
                                            .oldLayout = from,
                                            .newLayout = to,
                                            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                            .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                                            .image = image,
                                            .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    };

    struct allocation
    {
        VkBuffer buffer;
        VkDeviceMemory memory;
        VkDeviceSize size;
    };
    std::vector<allocation> live;
    static std::atomic<int> vk_contexts = 0;
    auto rng = std::mt19937(1234 + vk_contexts++);

    while (!g_stop)
    {
        // Allocate a few, of mixed sizes and memory types, the way a test binary's contexts do.
        for (int i = 0; i < 8; ++i)
        {
            VkDeviceSize const size = VkDeviceSize(1) << (12 + rng() % 13); // 4 KiB .. 16 MiB
            auto const bci = VkBufferCreateInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                                                .size = size,
                                                .usage = VkBufferUsageFlags(g_descriptor_buffers
                                                           ? VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT
                                                                 | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT
                                                                 | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT
                                                           : VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT
                                                                 | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT)};
            VkBuffer buffer;
            vkCreateBuffer(device, &bci, nullptr, &buffer);
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(device, buffer, &req);
            VkMemoryPropertyFlags const want
                = !g_descriptor_buffers && rng() % 2 ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
                                                     : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
            uint32_t type = UINT32_MAX;
            for (uint32_t t = 0; t < mem.memoryTypeCount && type == UINT32_MAX; ++t)
                if ((req.memoryTypeBits & (1u << t)) && (mem.memoryTypes[t].propertyFlags & want) == want)
                    type = t;
            auto const flags = VkMemoryAllocateFlagsInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
                                                         .flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT};
            auto const mai = VkMemoryAllocateInfo{
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &flags, .allocationSize = req.size, .memoryTypeIndex = type};
            VkDeviceMemory memory;
            if (type == UINT32_MAX || vkAllocateMemory(device, &mai, nullptr, &memory) != VK_SUCCESS)
            {
                ++g_vk_alloc_fails;
                vkDestroyBuffer(device, buffer, nullptr);
                continue;
            }
            vkBindBufferMemory(device, buffer, memory, 0);
            auto const bdai = VkBufferDeviceAddressInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer};
            auto const at = vkGetBufferDeviceAddress(device, &bdai);
            {
                auto const r = va_range{at, at + req.size};
                std::lock_guard lock(g_mutex);
                for (auto const& d : g_d3d_ranges)
                    if (overlaps(r, d))
                    {
                        std::printf("OVERLAP: vulkan buffer [0x%llX, 0x%llX) inside live D3D12 [0x%llX, 0x%llX)\n",
                                    (unsigned long long)r.begin, (unsigned long long)r.end, (unsigned long long)d.begin,
                                    (unsigned long long)d.end);
                        std::fflush(stdout);
                        g_found = true;
                    }
            }
            live.push_back({buffer, memory, size});
            ++g_vk_allocs;
        }

        // Touch them on the GPU.
        vkResetCommandBuffer(cmd, 0);
        auto const begin = VkCommandBufferBeginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        vkBeginCommandBuffer(cmd, &begin);
        for (auto const& a : live)
            vkCmdFillBuffer(cmd, a.buffer, 0, VK_WHOLE_SIZE, 0x5A5A5A5A);

        // A descriptor buffer of its own this round, written, bound and read by a dispatch.
        VkBuffer descriptors;
        VkDeviceMemory descriptor_memory;
        auto const descriptors_address = make(64 * 1024,
                                              VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
                                              VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, descriptors,
                                              descriptor_memory);
        void* mapped = nullptr;
        vkMapMemory(device, descriptor_memory, 0, VK_WHOLE_SIZE, 0, &mapped);
        auto const address_info = VkDescriptorAddressInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT, .address = target_address, .range = 256};
        auto const dgi = VkDescriptorGetInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT,
                                                .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                                .data = {.pStorageBuffer = &address_info}};
        get_descriptor(device, &dgi, dbp.storageBufferDescriptorSize, mapped);
        auto const dbbi = VkDescriptorBufferBindingInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
                                                           .address = descriptors_address,
                                                           .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        bind_buffers(cmd, 1, &dbbi);
        uint32_t const index = 0;
        VkDeviceSize const offset = 0;
        set_offsets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_layout, 0, 1, &index, &offset);
        vkCmdDispatch(cmd, 1, 1, 1);
        full_barrier();

        if (g_vk_raster)
        {
            auto const src_info = VkDescriptorAddressInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT, .address = src_address, .range = 256};
            auto const sgi = VkDescriptorGetInfoEXT{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .data = {.pStorageBuffer = &src_info}};
            get_descriptor(device, &sgi, dbp.storageBufferDescriptorSize, static_cast<char*>(mapped) + k_draw_offset);

            image_barrier(VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
            auto const color = VkRenderingAttachmentInfo{.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                                         .imageView = view,
                                                         .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                                         .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                                         .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
            auto const ri = VkRenderingInfo{.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                            .renderArea = {{0, 0}, {k_side, k_side}},
                                            .layerCount = 1,
                                            .colorAttachmentCount = 1,
                                            .pColorAttachments = &color};
            vkCmdBeginRendering(cmd, &ri);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_pipeline);
            set_offsets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, draw_layout, 0, 1, &index, &k_draw_offset);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            vkCmdEndRendering(cmd);
            image_barrier(VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
            auto const region = VkBufferImageCopy{.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {k_side, k_side, 1}};
            vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, draw_back, 1, &region);
            ++g_vk_draws;
        }
        if (ray_queries)
        {
            auto const agi = VkDescriptorGetInfoEXT{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, .data = {.accelerationStructure = tlas_address}};
            get_descriptor(device, &agi, dbp.accelerationStructureDescriptorSize, static_cast<char*>(mapped) + k_trace_offset + trace_binding_offsets[0]);
            auto const hits_info = VkDescriptorAddressInfoEXT{.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_ADDRESS_INFO_EXT, .address = hits_address, .range = 256};
            auto const hgi = VkDescriptorGetInfoEXT{
                .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_GET_INFO_EXT, .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .data = {.pStorageBuffer = &hits_info}};
            get_descriptor(device, &hgi, dbp.storageBufferDescriptorSize, static_cast<char*>(mapped) + k_trace_offset + trace_binding_offsets[1]);

            vkCmdFillBuffer(cmd, hits, 0, VK_WHOLE_SIZE, 0);
            full_barrier();
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, trace_pipeline);
            set_offsets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, trace_layout, 0, 1, &index, &k_trace_offset);
            vkCmdDispatch(cmd, 1, 1, 1);
            full_barrier();
            auto const copy = VkBufferCopy{.size = 256};
            vkCmdCopyBuffer(cmd, hits, hits_back, 1, &copy);
            ++g_vk_traces;
        }
        auto const to_host = VkMemoryBarrier{
            .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &to_host, 0, nullptr, 0, nullptr);
        vkEndCommandBuffer(cmd);
        auto const submit = VkSubmitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
        vkQueueSubmit(queue, 1, &submit, fence);
        if (vkWaitForFences(device, 1, &fence, VK_TRUE, 10'000'000'000ull) != VK_SUCCESS)
        {
            std::printf("vulkan round %llu did not finish\n", (unsigned long long)g_vk_rounds.load());
            std::fflush(stdout);
            g_found = true;
            return 1;
        }
        vkResetFences(device, 1, &fence);
        vkDestroyBuffer(device, descriptors, nullptr);
        vkFreeMemory(device, descriptor_memory, nullptr);
        ++g_vk_rounds;
        if ((g_vk_raster && (texels[0] != 7.0f || texels[k_side * k_side - 1] != 7.0f)) || (ray_queries && (hit_values[0] != 1 || hit_values[63] != 1)))
        {
            std::printf("vulkan round %llu: the %s read wrong values\n", (unsigned long long)g_vk_rounds.load(),
                        g_vk_raster && texels[0] != 7.0f ? "draw" : "trace");
            std::fflush(stdout);
            g_found = true;
            return 1;
        }

        // Free a random half.
        std::shuffle(live.begin(), live.end(), rng);
        while (live.size() > 24 || (!live.empty() && rng() % 2))
        {
            vkDestroyBuffer(device, live.back().buffer, nullptr);
            vkFreeMemory(device, live.back().memory, nullptr);
            live.pop_back();
        }
    }

    vkDeviceWaitIdle(device);
    for (auto const& a : live)
    {
        vkDestroyBuffer(device, a.buffer, nullptr);
        vkFreeMemory(device, a.memory, nullptr);
    }
    if (ray_queries)
    {
        destroy_as(device, tlas, nullptr);
        destroy_as(device, blas, nullptr);
    }
    for (auto const& [buffer, memory] : owned)
    {
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
    }
    if (g_vk_raster)
    {
        vkDestroyImageView(device, view, nullptr);
        vkDestroyImage(device, image, nullptr);
        vkFreeMemory(device, image_memory, nullptr);
    }
    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    ((PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"))(instance, messenger,
                                                                                                           nullptr);
    vkDestroyInstance(instance, nullptr);
    return 0;
}

// ----------------------------------------------------------------------------------------------------------------- d3d12

char const* k_shader = R"(
ByteAddressBuffer src : register(t0);
RWByteAddressBuffer dst : register(u0);
[numthreads(64, 1, 1)]
void main(uint i : SV_DispatchThreadID) { dst.Store(i * 4, src.Load(i * 4) + 1); }
)";

constexpr UINT k_heap_descriptors = 262144; // sg's: 8 MiB of 32-byte descriptors
constexpr UINT k_elements = 4096;

void report_removal(ID3D12Device* device)
{
    std::printf("D3D12 device removed: 0x%08lX\n", (unsigned long)device->GetDeviceRemovedReason());
    ComPtr<ID3D12DeviceRemovedExtendedData1> dred;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dred))))
    {
        D3D12_DRED_PAGE_FAULT_OUTPUT1 fault = {};
        if (SUCCEEDED(dred->GetPageFaultAllocationOutput1(&fault)) && fault.PageFaultVA)
        {
            std::printf("  page fault at GPU VA 0x%llX\n", (unsigned long long)fault.PageFaultVA);
            for (auto* n = fault.pHeadExistingAllocationNode; n; n = n->pNext)
                std::printf("    live %d %ls\n", int(n->AllocationType), n->ObjectNameW ? n->ObjectNameW : L"");
            for (auto* n = fault.pHeadRecentFreedAllocationNode; n; n = n->pNext)
                std::printf("    freed %d %ls\n", int(n->AllocationType), n->ObjectNameW ? n->ObjectNameW : L"");
        }
    }
    std::fflush(stdout);
}

int d3d12_main(char const* adapter_name, std::string& d3d_name, uint64_t& dispatches, uint64_t limit = 0)
{
    uint64_t const first_dispatch = dispatches;
    ComPtr<ID3D12DeviceFactory> agility;
    if (g_agility)
    {
        ComPtr<ID3D12SDKConfiguration1> configuration;
        if (FAILED(D3D12GetInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&configuration)))
            || FAILED(configuration->CreateDeviceFactory(g_agility_version, g_agility, IID_PPV_ARGS(&agility))))
        {
            std::printf("the Agility SDK %u in %s did not load\n", g_agility_version, g_agility);
            return 2;
        }
    }
    ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dred;
    if (agility ? SUCCEEDED(agility->GetConfigurationInterface(CLSID_D3D12DeviceRemovedExtendedData, IID_PPV_ARGS(&dred)))
                : SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred))))
    {
        dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
        dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
    }

    ComPtr<IDXGIFactory6> factory;
    CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    ComPtr<IDXGIAdapter1> adapter;
    std::wstring const wanted = widen(adapter_name);
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i)
    {
        DXGI_ADAPTER_DESC1 desc;
        adapter->GetDesc1(&desc);
        if (std::wstring(desc.Description).find(wanted) != std::wstring::npos)
        {
            for (wchar_t const* c = desc.Description; *c; ++c)
                d3d_name += char(*c);
            break;
        }
        adapter.Reset();
    }
    if (!adapter)
        return 2;

    // One device for every context, as the system runtime's D3D12CreateDevice hands back and sg shares on Agility.
    static std::mutex device_mutex;
    static ComPtr<ID3D12Device> shared_device;
    ComPtr<ID3D12Device> device;
    {
        std::lock_guard lock(device_mutex);
        if (!shared_device
            && FAILED(agility ? agility->CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&shared_device))
                              : D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&shared_device))))
            return 2;
        device = shared_device;
    }

    auto const qd = D3D12_COMMAND_QUEUE_DESC{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
    ComPtr<ID3D12CommandQueue> queue;
    device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    ComPtr<ID3D12CommandAllocator> alloc;
    device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc));
    ComPtr<ID3D12GraphicsCommandList> list;
    device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    list->Close();
    ComPtr<ID3D12Fence> fence;
    device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    uint64_t fence_value = 0;

    auto const hd = D3D12_DESCRIPTOR_HEAP_DESC{
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, .NumDescriptors = k_heap_descriptors, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    ComPtr<ID3D12DescriptorHeap> heap;
    if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap))))
        return 2;
    heap->SetName(L"repro shader-visible heap");
    // A shader-visible sampler heap beside it, bound with it, as sg's contexts carry one.
    auto const shd = D3D12_DESCRIPTOR_HEAP_DESC{
        .Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, .NumDescriptors = 256, .Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
    ComPtr<ID3D12DescriptorHeap> sampler_heap;
    if (g_sampler_heap && FAILED(device->CreateDescriptorHeap(&shd, IID_PPV_ARGS(&sampler_heap))))
        return 2;
    if (sampler_heap)
    {
        auto const sd = D3D12_SAMPLER_DESC{.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR,
                                           .AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                           .AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                           .AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                           .MaxLOD = 1000.0f};
        device->CreateSampler(&sd, sampler_heap->GetCPUDescriptorHandleForHeapStart());
    }
    UINT const increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto const heap_range = va_range{heap->GetGPUDescriptorHandleForHeapStart().ptr,
                                     heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(increment) * k_heap_descriptors};
    auto heap_range_now = heap_range;
    {
        std::lock_guard lock(g_mutex);
        if (limit == 0)
            g_d3d_ranges.push_back(heap_range);
    }
    if (limit == 0)
        std::printf("D3D12 heap [0x%llX, 0x%llX)\n", (unsigned long long)heap_range.begin, (unsigned long long)heap_range.end);

    // Root signature: one table of an SRV and a UAV.
    D3D12_DESCRIPTOR_RANGE ranges[2] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, 1},
    };
    D3D12_ROOT_PARAMETER param = {};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    param.DescriptorTable = {2, ranges};
    auto const rsd = D3D12_ROOT_SIGNATURE_DESC{.NumParameters = 1, .pParameters = &param};
    ComPtr<ID3DBlob> blob, error;
    D3D12SerializeRootSignature(&rsd, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
    ComPtr<ID3D12RootSignature> root;
    device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root));

    // DXIL from DXC (cs.dxil, `dxc -T cs_6_0 -E main cs.hlsl`) unless --dxbc asks for FXC's bytecode of the same source.
    std::vector<char> dxil;
    ComPtr<ID3DBlob> cs;
    D3D12_SHADER_BYTECODE code = {};
    if (g_dxbc)
    {
        if (FAILED(D3DCompile(k_shader, std::strlen(k_shader), "cs", nullptr, nullptr, "main", "cs_5_1", 0, 0, &cs, &error)))
            return 2;
        code = {cs->GetBufferPointer(), cs->GetBufferSize()};
    }
    else
    {
        if (FILE* f = std::fopen("cs.dxil", "rb"))
        {
            std::fseek(f, 0, SEEK_END);
            dxil.resize(size_t(std::ftell(f)));
            std::fseek(f, 0, SEEK_SET);
            std::fread(dxil.data(), 1, dxil.size(), f);
            std::fclose(f);
        }
        if (dxil.empty())
            return 2;
        code = {dxil.data(), dxil.size()};
    }
    auto const psd = D3D12_COMPUTE_PIPELINE_STATE_DESC{.pRootSignature = root.Get(), .CS = code};
    ComPtr<ID3D12PipelineState> pso;
    if (FAILED(device->CreateComputePipelineState(&psd, IID_PPV_ARGS(&pso))))
        return 2;

    auto make_buffer = [&](D3D12_HEAP_TYPE type, UINT64 size, D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state)
    {
        auto const hp = D3D12_HEAP_PROPERTIES{.Type = type};
        auto const rd = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                            .Width = size,
                                            .Height = 1,
                                            .DepthOrArraySize = 1,
                                            .MipLevels = 1,
                                            .SampleDesc = {1, 0},
                                            .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                                            .Flags = flags};
        ComPtr<ID3D12Resource> r;
        device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, state, nullptr, IID_PPV_ARGS(&r));
        return r;
    };

    UINT64 const bytes = k_elements * 4;
    auto src = make_buffer(D3D12_HEAP_TYPE_UPLOAD, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
    auto dst = make_buffer(D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    auto back = make_buffer(D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    {
        std::lock_guard lock(g_mutex);
        for (auto* r : {src.Get(), dst.Get(), back.Get()})
            if (limit == 0)
                g_d3d_ranges.push_back({r->GetGPUVirtualAddress(), r->GetGPUVirtualAddress() + bytes});
    }
    uint32_t* in = nullptr;
    src->Map(0, nullptr, reinterpret_cast<void**>(&in));
    for (UINT i = 0; i < k_elements; ++i)
        in[i] = i;

    // Two copy queues of the context's own, as sg's upload and download actors have: an upload into a default buffer,
    // and a readback of it, which the direct queue waits on before its first list.
    ComPtr<ID3D12CommandQueue> copy_queues[2];
    ComPtr<ID3D12Fence> copy_fence;
    ComPtr<ID3D12Resource> uploaded, downloaded;
    std::vector<ComPtr<ID3D12CommandAllocator>> copy_allocators;
    std::vector<ComPtr<ID3D12GraphicsCommandList>> copy_lists;
    if (g_copy_queues)
    {
        auto const cqd = D3D12_COMMAND_QUEUE_DESC{.Type = D3D12_COMMAND_LIST_TYPE_COPY};
        for (auto& q : copy_queues)
            device->CreateCommandQueue(&cqd, IID_PPV_ARGS(&q));
        device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copy_fence));
        uploaded = make_buffer(D3D12_HEAP_TYPE_DEFAULT, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COMMON);
        downloaded = make_buffer(D3D12_HEAP_TYPE_READBACK, bytes, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
        for (int q = 0; q < 2; ++q)
        {
            ComPtr<ID3D12CommandAllocator> ca;
            device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(&ca));
            ComPtr<ID3D12GraphicsCommandList> cl;
            device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, ca.Get(), nullptr, IID_PPV_ARGS(&cl));
            if (q == 0)
                cl->CopyBufferRegion(uploaded.Get(), 0, src.Get(), 0, bytes);
            else
                cl->CopyBufferRegion(downloaded.Get(), 0, uploaded.Get(), 0, bytes);
            cl->Close();
            copy_allocators.push_back(ca);
            copy_lists.push_back(cl);
            if (q == 1)
                copy_queues[1]->Wait(copy_fence.Get(), 1);
            ID3D12CommandList* cls[] = {cl.Get()};
            copy_queues[q]->ExecuteCommandLists(1, cls);
            copy_queues[q]->Signal(copy_fence.Get(), UINT64(q + 1));
        }
        queue->Wait(copy_fence.Get(), 2);
    }

    auto const read_file = [](char const* path)
    {
        std::vector<char> v;
        if (FILE* f = std::fopen(path, "rb"))
        {
            std::fseek(f, 0, SEEK_END);
            v.resize(size_t(std::ftell(f)));
            std::fseek(f, 0, SEEK_SET);
            std::fread(v.data(), 1, v.size(), f);
            std::fclose(f);
        }
        return v;
    };
    auto const wait_idle = [&]
    {
        queue->Signal(fence.Get(), ++fence_value);
        HANDLE const e = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        fence->SetEventOnCompletion(fence_value, e);
        WaitForSingleObject(e, INFINITE);
        CloseHandle(e);
    };

    // Raster: a full-screen triangle into an 8 x 8 target, its pixel shader reading src[7] through the same table.
    constexpr UINT k_side = 8;
    constexpr UINT k_pitch = D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
    ComPtr<ID3D12PipelineState> raster_pso;
    ComPtr<ID3D12Resource> target, target_back;
    ComPtr<ID3D12DescriptorHeap> rtv_heap;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = {};
    if (g_raster)
    {
        auto const vs = read_file("vs.dxil");
        auto const ps = read_file("ps.dxil");
        if (vs.empty() || ps.empty())
            return 2;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC g = {};
        g.pRootSignature = root.Get();
        g.VS = {vs.data(), vs.size()};
        g.PS = {ps.data(), ps.size()};
        g.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        g.SampleMask = UINT_MAX;
        g.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        g.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        g.RasterizerState.DepthClipEnable = TRUE;
        g.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        g.NumRenderTargets = 1;
        g.RTVFormats[0] = DXGI_FORMAT_R32_FLOAT;
        g.SampleDesc = {1, 0};
        if (FAILED(device->CreateGraphicsPipelineState(&g, IID_PPV_ARGS(&raster_pso))))
            return 2;

        auto const hp = D3D12_HEAP_PROPERTIES{.Type = D3D12_HEAP_TYPE_DEFAULT};
        auto const rd = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                            .Width = k_side,
                                            .Height = k_side,
                                            .DepthOrArraySize = 1,
                                            .MipLevels = 1,
                                            .Format = DXGI_FORMAT_R32_FLOAT,
                                            .SampleDesc = {1, 0},
                                            .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
        if (FAILED(device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr,
                                                   IID_PPV_ARGS(&target))))
            return 2;
        auto const rtv_desc = D3D12_DESCRIPTOR_HEAP_DESC{.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV, .NumDescriptors = 1};
        device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap));
        rtv = rtv_heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(target.Get(), nullptr, rtv);
        target_back = make_buffer(D3D12_HEAP_TYPE_READBACK, k_pitch * k_side, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    }

    // Ray tracing: one triangle in a BLAS, one instance of it in a TLAS, traced by inline ray queries through a table.
    ComPtr<ID3D12Device5> device5;
    device.As(&device5);
    ComPtr<ID3D12GraphicsCommandList4> list4;
    list.As(&list4);
    D3D12_FEATURE_DATA_D3D12_OPTIONS5 options5 = {};
    device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &options5, sizeof(options5));
    bool const ray_queries = g_ray_queries && device5 && list4 && options5.RaytracingTier >= D3D12_RAYTRACING_TIER_1_1;
    ComPtr<ID3D12PipelineState> rq_pso;
    ComPtr<ID3D12Resource> vertices, instances, blas, tlas, scratch, hits, hits_back;
    if (ray_queries)
    {
        auto const rq = read_file("rq.dxil");
        if (rq.empty())
            return 2;
        auto const rqd = D3D12_COMPUTE_PIPELINE_STATE_DESC{.pRootSignature = root.Get(), .CS = {rq.data(), rq.size()}};
        if (FAILED(device->CreateComputePipelineState(&rqd, IID_PPV_ARGS(&rq_pso))))
            return 2;

        float const triangle[9] = {-1, -1, 0, 1, -1, 0, 0, 1, 0};
        vertices = make_buffer(D3D12_HEAP_TYPE_UPLOAD, sizeof(triangle), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        void* mapped = nullptr;
        vertices->Map(0, nullptr, &mapped);
        std::memcpy(mapped, triangle, sizeof(triangle));

        D3D12_RAYTRACING_GEOMETRY_DESC geometry = {};
        geometry.Type = D3D12_RAYTRACING_GEOMETRY_TYPE_TRIANGLES;
        geometry.Flags = D3D12_RAYTRACING_GEOMETRY_FLAG_OPAQUE;
        geometry.Triangles.VertexBuffer = {vertices->GetGPUVirtualAddress(), 12};
        geometry.Triangles.VertexFormat = DXGI_FORMAT_R32G32B32_FLOAT;
        geometry.Triangles.VertexCount = 3;
        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS bottom = {};
        bottom.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
        bottom.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        bottom.NumDescs = 1;
        bottom.pGeometryDescs = &geometry;
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO bottom_info = {};
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&bottom, &bottom_info);
        blas = make_buffer(D3D12_HEAP_TYPE_DEFAULT, bottom_info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);

        D3D12_RAYTRACING_INSTANCE_DESC instance = {};
        instance.Transform[0][0] = instance.Transform[1][1] = instance.Transform[2][2] = 1;
        instance.InstanceMask = 0xFF;
        instance.AccelerationStructure = blas->GetGPUVirtualAddress();
        instances = make_buffer(D3D12_HEAP_TYPE_UPLOAD, sizeof(instance), D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_GENERIC_READ);
        instances->Map(0, nullptr, &mapped);
        std::memcpy(mapped, &instance, sizeof(instance));

        D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_INPUTS top = {};
        top.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
        top.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
        top.NumDescs = 1;
        top.InstanceDescs = instances->GetGPUVirtualAddress();
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_PREBUILD_INFO top_info = {};
        device5->GetRaytracingAccelerationStructurePrebuildInfo(&top, &top_info);
        tlas = make_buffer(D3D12_HEAP_TYPE_DEFAULT, top_info.ResultDataMaxSizeInBytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                           D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE);
        scratch = make_buffer(D3D12_HEAP_TYPE_DEFAULT, std::max(bottom_info.ScratchDataSizeInBytes, top_info.ScratchDataSizeInBytes),
                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        alloc->Reset();
        list->Reset(alloc.Get(), nullptr);
        auto const build_bottom = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
            .DestAccelerationStructureData = blas->GetGPUVirtualAddress(), .Inputs = bottom, .ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress()};
        list4->BuildRaytracingAccelerationStructure(&build_bottom, 0, nullptr);
        D3D12_RESOURCE_BARRIER uav_barrier = {};
        uav_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav_barrier.UAV.pResource = blas.Get();
        list->ResourceBarrier(1, &uav_barrier);
        auto const build_top = D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC{
            .DestAccelerationStructureData = tlas->GetGPUVirtualAddress(), .Inputs = top, .ScratchAccelerationStructureData = scratch->GetGPUVirtualAddress()};
        list4->BuildRaytracingAccelerationStructure(&build_top, 0, nullptr);
        list->Close();
        ID3D12CommandList* build_lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, build_lists);
        wait_idle();

        hits = make_buffer(D3D12_HEAP_TYPE_DEFAULT, 256, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        hits_back = make_buffer(D3D12_HEAP_TYPE_READBACK, 256, D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST);
    }

    static std::atomic<int> contexts = 0;
    auto rng = std::mt19937(5678 + contexts++);
    HANDLE const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    int result = 0;
    uint64_t heaps_made = 1;
    while (!g_stop && (limit == 0 || dispatches - first_dispatch < limit))
    {
        // A new heap now and then, the old one released once the GPU is past it (every dispatch is waited for), the way
        // a test binary's contexts come and go.
        if (g_cycle_heaps && dispatches > 0 && dispatches % 500 == 0)
        {
            ComPtr<ID3D12DescriptorHeap> next;
            if (FAILED(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&next))))
                return 2;
            next->SetName(L"repro shader-visible heap");
            auto const next_range = va_range{next->GetGPUDescriptorHandleForHeapStart().ptr,
                                             next->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(increment) * k_heap_descriptors};
            {
                std::lock_guard lock(g_mutex);
                for (auto& r : g_d3d_ranges)
                    if (r.begin == heap_range_now.begin)
                        r = next_range;
            }
            heap_range_now = next_range;
            heap = next;
            ++heaps_made;
        }

        // A fresh pair of slots each time, anywhere in the heap, so every page of it is read over the run.
        UINT const slot = (rng() % (k_heap_descriptors / 2)) * 2;
        auto cpu = heap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += SIZE_T(slot) * increment;
        auto const srv = D3D12_SHADER_RESOURCE_VIEW_DESC{.Format = DXGI_FORMAT_R32_TYPELESS,
                                                         .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
                                                         .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
                                                         .Buffer = {0, k_elements, 0, D3D12_BUFFER_SRV_FLAG_RAW}};
        device->CreateShaderResourceView(src.Get(), &srv, cpu);
        cpu.ptr += increment;
        auto const uav = D3D12_UNORDERED_ACCESS_VIEW_DESC{.Format = DXGI_FORMAT_R32_TYPELESS,
                                                          .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                          .Buffer = {0, k_elements, 0, 0, D3D12_BUFFER_UAV_FLAG_RAW}};
        device->CreateUnorderedAccessView(dst.Get(), nullptr, &uav, cpu);

        // The ray-query table at a pair of slots of its own.
        UINT rq_slot = (rng() % (k_heap_descriptors / 2)) * 2;
        if (rq_slot == slot)
            rq_slot = (slot + 2) % k_heap_descriptors;
        if (ray_queries)
        {
            auto c = heap->GetCPUDescriptorHandleForHeapStart();
            c.ptr += SIZE_T(rq_slot) * increment;
            D3D12_SHADER_RESOURCE_VIEW_DESC as = {};
            as.ViewDimension = D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
            as.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            as.RaytracingAccelerationStructure.Location = tlas->GetGPUVirtualAddress();
            device->CreateShaderResourceView(nullptr, &as, c);
            c.ptr += increment;
            auto const hits_uav = D3D12_UNORDERED_ACCESS_VIEW_DESC{.Format = DXGI_FORMAT_R32_TYPELESS,
                                                                   .ViewDimension = D3D12_UAV_DIMENSION_BUFFER,
                                                                   .Buffer = {0, 64, 0, 0, D3D12_BUFFER_UAV_FLAG_RAW}};
            device->CreateUnorderedAccessView(hits.Get(), nullptr, &hits_uav, c);
        }

        alloc->Reset();
        list->Reset(alloc.Get(), pso.Get());
        ID3D12DescriptorHeap* heaps[] = {heap.Get(), sampler_heap.Get()};
        list->SetDescriptorHeaps(sampler_heap ? 2 : 1, heaps);
        list->SetComputeRootSignature(root.Get());
        auto gpu = heap->GetGPUDescriptorHandleForHeapStart();
        gpu.ptr += uint64_t(slot) * increment;
        list->SetComputeRootDescriptorTable(0, gpu);
        list->Dispatch(k_elements / 64, 1, 1);
        D3D12_RESOURCE_BARRIER barrier = {};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition = {dst.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
        list->ResourceBarrier(1, &barrier);
        list->CopyResource(back.Get(), dst.Get());
        barrier.Transition = {dst.Get(), 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
        list->ResourceBarrier(1, &barrier);
        if (g_raster)
        {
            list->SetGraphicsRootSignature(root.Get());
            list->SetGraphicsRootDescriptorTable(0, gpu);
            list->SetPipelineState(raster_pso.Get());
            float const clear[4] = {0, 0, 0, 0};
            list->ClearRenderTargetView(rtv, clear, 0, nullptr);
            list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
            auto const viewport = D3D12_VIEWPORT{0, 0, float(k_side), float(k_side), 0, 1};
            auto const scissor = D3D12_RECT{0, 0, LONG(k_side), LONG(k_side)};
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->DrawInstanced(3, 1, 0, 0);
            barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
            list->ResourceBarrier(1, &barrier);
            D3D12_TEXTURE_COPY_LOCATION to = {};
            to.pResource = target_back.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            to.PlacedFootprint.Footprint = {DXGI_FORMAT_R32_FLOAT, k_side, k_side, 1, k_pitch};
            D3D12_TEXTURE_COPY_LOCATION from = {};
            from.pResource = target.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
            barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET};
            list->ResourceBarrier(1, &barrier);
        }
        if (ray_queries)
        {
            auto table = heap->GetGPUDescriptorHandleForHeapStart();
            table.ptr += uint64_t(rq_slot) * increment;
            list->SetPipelineState(rq_pso.Get());
            list->SetComputeRootSignature(root.Get());
            list->SetComputeRootDescriptorTable(0, table);
            list->Dispatch(1, 1, 1);
            barrier.Transition = {hits.Get(), 0, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE};
            list->ResourceBarrier(1, &barrier);
            list->CopyBufferRegion(hits_back.Get(), 0, hits.Get(), 0, 256);
            barrier.Transition = {hits.Get(), 0, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
            list->ResourceBarrier(1, &barrier);
        }
        list->Close();
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        queue->Signal(fence.Get(), ++fence_value);
        fence->SetEventOnCompletion(fence_value, event);
        WaitForSingleObject(event, INFINITE);

        if (FAILED(device->GetDeviceRemovedReason()))
        {
            report_removal(device.Get());
            result = 1;
            break;
        }
        ++dispatches;

        uint32_t* out = nullptr;
        auto const read = D3D12_RANGE{0, bytes};
        back->Map(0, &read, reinterpret_cast<void**>(&out));
        bool const ok = out[0] == 1 && out[k_elements - 1] == k_elements;
        auto const none = D3D12_RANGE{0, 0};
        back->Unmap(0, &none);
        bool raster_ok = true, rq_ok = true;
        if (g_raster)
        {
            float* texels = nullptr;
            auto const all = D3D12_RANGE{0, k_pitch * k_side};
            target_back->Map(0, &all, reinterpret_cast<void**>(&texels));
            raster_ok = texels[0] == 7.0f && texels[(k_side - 1) * (k_pitch / 4) + k_side - 1] == 7.0f;
            target_back->Unmap(0, &none);
        }
        if (ray_queries)
        {
            uint32_t* h = nullptr;
            auto const all = D3D12_RANGE{0, 256};
            hits_back->Map(0, &all, reinterpret_cast<void**>(&h));
            rq_ok = h[0] == 1 && h[63] == 1;
            hits_back->Unmap(0, &none);
        }
        if (!raster_ok || !rq_ok)
        {
            std::printf("D3D12 iteration %llu: %s wrong at slots %u and %u\n", (unsigned long long)dispatches,
                        !raster_ok ? "the draw" : "the ray query", slot, rq_slot);
            std::fflush(stdout);
            result = 1;
            break;
        }
        if (!ok)
        {
            std::printf("D3D12 dispatch %llu read wrong values at slot %u\n", (unsigned long long)dispatches, slot);
            std::fflush(stdout);
            result = 1;
            break;
        }
    }
    CloseHandle(event);
    if (result)
        g_found = true;
    return result;
}
} // namespace

int main(int argc, char** argv)
{
    char const* adapter = "Radeon(TM) Graphics";
    int seconds = 60;
    bool vulkan = true;
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--adapter") && i + 1 < argc)
            adapter = argv[++i];
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc)
            seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--no-vulkan"))
            vulkan = false;
        else if (!std::strcmp(argv[i], "--no-raster"))
            g_raster = false;
        else if (!std::strcmp(argv[i], "--no-ray-queries"))
            g_ray_queries = false;
        else if (!std::strcmp(argv[i], "--no-vk-raster"))
            g_vk_raster = false;
        else if (!std::strcmp(argv[i], "--no-vk-ray-queries"))
            g_vk_ray_queries = false;
        else if (!std::strcmp(argv[i], "--one-vk-context"))
            g_vk_contexts = 1;
        else if (!std::strcmp(argv[i], "--dxbc"))
            g_dxbc = true;
        else if (!std::strcmp(argv[i], "--one-context"))
            g_contexts = 1;
        else if (!std::strcmp(argv[i], "--plain-buffers"))
            g_descriptor_buffers = false;
        else if (!std::strcmp(argv[i], "--churn") && i + 1 < argc)
            g_churn = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--churn-iterations") && i + 1 < argc)
            g_churn_iterations = uint64_t(std::atoi(argv[++i]));
        else if (!std::strcmp(argv[i], "--no-sampler-heap"))
            g_sampler_heap = false;
        else if (!std::strcmp(argv[i], "--no-copy-queues"))
            g_copy_queues = false;
        else if (!std::strcmp(argv[i], "--one-heap"))
            g_cycle_heaps = false;
        else if (!std::strcmp(argv[i], "--agility") && i + 1 < argc)
            g_agility = argv[++i];
        else if (!std::strcmp(argv[i], "--agility-version") && i + 1 < argc)
            g_agility_version = UINT(std::atoi(argv[++i]));
    }

    std::string d3d_name, vk_name;
    uint64_t dispatches = 0;
    int d3d_result = 0, vk_result = 0;
    // Vulkan first, as a test binary brings its contexts up: its device and descriptor buffers exist before D3D12's.
    std::thread vk, vk2;
    std::string vk_name2;
    int vk_result2 = 0;
    if (vulkan)
    {
        vk = std::thread([&] { vk_result = vulkan_main(adapter, vk_name); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        if (g_vk_contexts > 1)
        {
            vk2 = std::thread([&] { vk_result2 = vulkan_main(adapter, vk_name2); });
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
    }
    std::string d3d_name2;
    uint64_t dispatches2 = 0;
    int d3d_result2 = 0;
    auto d3d = std::thread([&] { d3d_result = d3d12_main(adapter, d3d_name, dispatches); });
    std::thread d3d2;
    if (g_contexts > 1)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        d3d2 = std::thread([&] { d3d_result2 = d3d12_main(adapter, d3d_name2, dispatches2); });
    }

    std::vector<std::thread> churners;
    std::atomic<int> churn_result = 0;
    std::atomic<uint64_t> churn_dispatches = 0;
    for (int c = 0; c < g_churn; ++c)
        churners.emplace_back([&]
        {
            std::string name;
            while (!g_stop && !g_found)
            {
                uint64_t n = 0;
                int const r = d3d12_main(adapter, name, n, g_churn_iterations);
                churn_dispatches += n;
                ++g_contexts_made;
                if (r != 0)
                {
                    churn_result = r;
                    break;
                }
            }
        });

    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!g_found && std::chrono::steady_clock::now() < deadline && d3d_result == 0 && d3d_result2 == 0 && vk_result == 0 && vk_result2 == 0 && churn_result == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    g_stop = true;
    for (auto& t : churners)
        t.join();
    if (churn_result == 1)
        g_found = true;
    std::printf("churn: %llu contexts made, %llu dispatches in them\n", (unsigned long long)g_contexts_made.load(), (unsigned long long)churn_dispatches.load());
    d3d.join();
    if (d3d2.joinable())
        d3d2.join();
    dispatches += dispatches2;
    if (d3d_result2 == 2)
        d3d_result = 2;
    if (vk.joinable())
        vk.join();
    if (vk2.joinable())
        vk2.join();
    if (vk_result2 == 2)
        vk_result = 2;

    std::printf("d3d12 (%s runtime) on '%s', vulkan on '%s': %llu dispatches, %llu vulkan binds, %llu unbinds, %llu rounds, %llu draws, %llu traces, %llu allocations, %llu failed\n", g_agility ? "Agility" : "system", d3d_name.c_str(),
                vulkan ? vk_name.c_str() : "(off)", (unsigned long long)dispatches, (unsigned long long)g_vk_binds,
                (unsigned long long)g_vk_unbinds, (unsigned long long)g_vk_rounds.load(), (unsigned long long)g_vk_draws.load(), (unsigned long long)g_vk_traces.load(), (unsigned long long)g_vk_allocs.load(), (unsigned long long)g_vk_alloc_fails.load());
    if (d3d_result == 2 || vk_result == 2)
        return 2;
    return g_found ? 1 : 0;
}

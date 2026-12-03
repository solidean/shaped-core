// One process, one GPU, two APIs: D3D12 contexts run compute through shader-visible descriptor heaps.
// Meanwhile a Vulkan device on the same adapter allocates, frees and binds descriptor buffers.
// Built to catch shaped-graphics' fault: on the Agility SDK, with Vulkan in the process, a D3D12 heap read lands 4 GiB high.
// It does NOT reproduce it yet; see readme.md.
//
//   repro.exe [--adapter "Radeon(TM) Graphics"] [--seconds 60] [--agility <dir holding D3D12Core.dll>]
//             [--agility-version 620] [--no-vulkan] [--one-context] [--one-heap] [--plain-buffers] [--dxbc]
//
// Reads cs.dxil and add.spv from the working directory.
// Exit 1: a D3D12 device removal, wrong values, or a Vulkan buffer inside a live D3D12 range; 0: none in the time
// given; 2: setup failed.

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

struct va_range
{
    uint64_t begin = 0, end = 0;
};
std::mutex g_mutex;
std::vector<va_range> g_d3d_ranges; // the live D3D12 heaps and buffers, by GPU VA
uint64_t g_vk_binds = 0, g_vk_unbinds = 0;
std::atomic<uint64_t> g_vk_rounds = 0, g_vk_allocs = 0, g_vk_alloc_fails = 0;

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

    auto report = VkPhysicalDeviceAddressBindingReportFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ADDRESS_BINDING_REPORT_FEATURES_EXT, .reportAddressBinding = VK_TRUE};
    auto dbf = VkPhysicalDeviceDescriptorBufferFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT, .pNext = &report, .descriptorBuffer = VK_TRUE};
    auto v12 = VkPhysicalDeviceVulkan12Features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &dbf, .bufferDeviceAddress = VK_TRUE};
    float const priority = 1;
    auto const qci = VkDeviceQueueCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
    char const* dev_ext[] = {VK_EXT_DEVICE_ADDRESS_BINDING_REPORT_EXTENSION_NAME, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME};
    auto const dci = VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                        .pNext = &v12,
                                        .queueCreateInfoCount = 1,
                                        .pQueueCreateInfos = &qci,
                                        .enabledExtensionCount = 2,
                                        .ppEnabledExtensionNames = dev_ext};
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

    std::vector<uint32_t> code;
    if (FILE* f = std::fopen(g_spv_path, "rb"))
    {
        std::fseek(f, 0, SEEK_END);
        code.resize(size_t(std::ftell(f)) / 4);
        std::fseek(f, 0, SEEK_SET);
        std::fread(code.data(), 4, code.size(), f);
        std::fclose(f);
    }
    if (code.empty())
    {
        std::printf("cannot read %s\n", g_spv_path);
        return 2;
    }
    auto const smci = VkShaderModuleCreateInfo{
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = code.size() * 4, .pCode = code.data()};
    VkShaderModule module;
    vkCreateShaderModule(device, &smci, nullptr, &module);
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

    struct allocation
    {
        VkBuffer buffer;
        VkDeviceMemory memory;
        VkDeviceSize size;
    };
    std::vector<allocation> live;
    auto rng = std::mt19937(1234);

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
        vkEndCommandBuffer(cmd);
        auto const submit = VkSubmitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
        vkQueueSubmit(queue, 1, &submit, fence);
        vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);
        vkResetFences(device, 1, &fence);
        vkDestroyBuffer(device, descriptors, nullptr);
        vkFreeMemory(device, descriptor_memory, nullptr);
        ++g_vk_rounds;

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

int d3d12_main(char const* adapter_name, std::string& d3d_name, uint64_t& dispatches)
{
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
    UINT const increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    auto const heap_range = va_range{heap->GetGPUDescriptorHandleForHeapStart().ptr,
                                     heap->GetGPUDescriptorHandleForHeapStart().ptr + uint64_t(increment) * k_heap_descriptors};
    auto heap_range_now = heap_range;
    {
        std::lock_guard lock(g_mutex);
        g_d3d_ranges.push_back(heap_range);
    }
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
            g_d3d_ranges.push_back({r->GetGPUVirtualAddress(), r->GetGPUVirtualAddress() + bytes});
    }
    uint32_t* in = nullptr;
    src->Map(0, nullptr, reinterpret_cast<void**>(&in));
    for (UINT i = 0; i < k_elements; ++i)
        in[i] = i;

    static std::atomic<int> contexts = 0;
    auto rng = std::mt19937(5678 + contexts++);
    HANDLE const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    int result = 0;
    uint64_t heaps_made = 1;
    while (!g_stop)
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

        alloc->Reset();
        list->Reset(alloc.Get(), pso.Get());
        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        list->SetDescriptorHeaps(1, heaps);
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
        else if (!std::strcmp(argv[i], "--dxbc"))
            g_dxbc = true;
        else if (!std::strcmp(argv[i], "--one-context"))
            g_contexts = 1;
        else if (!std::strcmp(argv[i], "--plain-buffers"))
            g_descriptor_buffers = false;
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
    std::thread vk;
    if (vulkan)
    {
        vk = std::thread([&] { vk_result = vulkan_main(adapter, vk_name); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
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

    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!g_found && std::chrono::steady_clock::now() < deadline && d3d_result == 0 && d3d_result2 == 0 && vk_result == 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    g_stop = true;
    d3d.join();
    if (d3d2.joinable())
        d3d2.join();
    dispatches += dispatches2;
    if (d3d_result2 == 2)
        d3d_result = 2;
    if (vk.joinable())
        vk.join();

    std::printf("d3d12 (%s runtime) on '%s', vulkan on '%s': %llu dispatches, %llu vulkan binds, %llu unbinds, %llu rounds, %llu allocations, %llu failed\n", g_agility ? "Agility" : "system", d3d_name.c_str(),
                vulkan ? vk_name.c_str() : "(off)", (unsigned long long)dispatches, (unsigned long long)g_vk_binds,
                (unsigned long long)g_vk_unbinds, (unsigned long long)g_vk_rounds.load(), (unsigned long long)g_vk_allocs.load(), (unsigned long long)g_vk_alloc_fails.load());
    if (d3d_result == 2 || vk_result == 2)
        return 2;
    return g_found ? 1 : 0;
}

// The cross-API form of ../repro.cc: a pending wait with work behind it in one API, against creation in the other.
// Nothing of shaped-core; D3D12, DXGI, the Vulkan loader and the C++ standard library.
//
//     repro.exe --wait vk|dx --create dx-device|vk-instance|vk-device|none [--device N] [--no-work] [--delay ms] [--timeout s]
//
// --wait vk         a Vulkan queue waits on an unsignalled timeline value, with one buffer fill behind it
// --wait dx         a D3D12 queue waits on an unsignalled fence value, with one buffer copy behind it
// --create ...      what another thread creates while the wait is pending; `none` is the control
// --device N        the Vulkan physical device, in the loader's order; the D3D12 adapter is the one with its LUID
// --no-work         the waiting submission carries nothing behind the wait (a control)
//
// The wait is released from a second queue of the waiting API after --delay.
// A D3D12 device is a per-adapter singleton within a process, so `dx-device` is only a real creation in a vk-wait run.
//
// Exit 0: every step finished.
// Exit 1: a step never finished within --timeout, reported before quick_exit.
// Exit 2: setup failed.
// Once a thread is stuck in the kernel the process cannot exit at all.

#include <d3d12.h>
#include <dxgi1_6.h>
#include <vulkan/vulkan.h>
#include <wrl/client.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d12.lib")
#pragma comment(lib, "dxgi.lib")

using Microsoft::WRL::ComPtr;

namespace
{
struct options
{
    std::string wait = "vk";
    std::string create = "none";
    int device = 0;
    bool work = true;
    int delay_ms = 3000;
    int timeout_secs = 15;
};

options parse(int argc, char** argv)
{
    auto o = options();
    for (auto i = 1; i < argc; ++i)
    {
        auto const a = std::string(argv[i]);
        auto next = [&] { return i + 1 < argc ? std::string(argv[++i]) : std::string(); };
        if (a == "--wait")
            o.wait = next();
        else if (a == "--create")
            o.create = next();
        else if (a == "--device")
            o.device = std::atoi(next().c_str());
        else if (a == "--no-work")
            o.work = false;
        else if (a == "--delay")
            o.delay_ms = std::atoi(next().c_str());
        else if (a == "--timeout")
            o.timeout_secs = std::atoi(next().c_str());
    }
    return o;
}

auto const g_start = std::chrono::steady_clock::now();

void step(char const* what)
{
    std::printf("[%7.0f ms] %s\n", std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_start).count(), what);
    std::fflush(stdout);
}

void check(bool ok, char const* what)
{
    if (!ok)
    {
        std::printf("%s failed\n", what);
        std::fflush(stdout);
        std::exit(2);
    }
}

std::atomic<bool> g_created = false;
std::atomic<bool> g_signalled = false;

VkApplicationInfo const g_app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
VkInstanceCreateInfo const g_instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &g_app};

/// Device `index` of a fresh instance, and its LUID.
VkPhysicalDevice physical_device(VkInstance instance, int index, LUID& luid)
{
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    auto all = std::vector<VkPhysicalDevice>(count);
    vkEnumeratePhysicalDevices(instance, &count, all.data());
    check(index >= 0 && uint32_t(index) < count, "--device");
    auto id = VkPhysicalDeviceIDProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    auto props = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &id};
    vkGetPhysicalDeviceProperties2(all[index], &props);
    check(id.deviceLUIDValid == VK_TRUE, "the device's LUID");
    std::memcpy(&luid, id.deviceLUID, sizeof(luid));
    std::printf("vulkan device %d: %s\n", index, props.properties.deviceName);
    return all[index];
}

/// The DXGI adapter with `luid`.
ComPtr<IDXGIAdapter1> dxgi_adapter(LUID luid)
{
    ComPtr<IDXGIFactory4> factory;
    check(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))), "CreateDXGIFactory2");
    ComPtr<IDXGIAdapter1> adapter;
    check(SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter))), "EnumAdapterByLuid");
    return adapter;
}

/// A D3D12 buffer on a default heap.
ComPtr<ID3D12Resource> dx_buffer(ID3D12Device* device, UINT64 size)
{
    auto const heap = D3D12_HEAP_PROPERTIES{.Type = D3D12_HEAP_TYPE_DEFAULT};
    auto const desc = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER,
                                          .Width = size,
                                          .Height = 1,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .SampleDesc = {.Count = 1},
                                          .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR};
    ComPtr<ID3D12Resource> buffer;
    check(SUCCEEDED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                                                    IID_PPV_ARGS(&buffer))),
          "CreateCommittedResource");
    return buffer;
}
} // namespace

int main(int argc, char** argv)
{
    auto const o = parse(argc, argv);
    check(o.wait == "vk" || o.wait == "dx", "--wait vk|dx");

    VkInstance instance = VK_NULL_HANDLE;
    check(vkCreateInstance(&g_instance_info, nullptr, &instance) == VK_SUCCESS, "vkCreateInstance");
    auto luid = LUID{};
    auto const gpu = physical_device(instance, o.device, luid);
    auto const adapter = dxgi_adapter(luid);
    auto adapter_desc = DXGI_ADAPTER_DESC1{};
    adapter->GetDesc1(&adapter_desc);
    std::printf("dxgi adapter: %ls\n", adapter_desc.Description);

    // The release, in whichever API waits.
    auto signal = std::function<void()>();

    // --- the pending wait ----------------------------------------------------------------------------------------
    VkDevice vk_device = VK_NULL_HANDLE;
    ComPtr<ID3D12Device> dx_device;
    if (o.wait == "vk")
    {
        float const priorities[] = {1.0f, 1.0f};
        auto const queue_info = VkDeviceQueueCreateInfo{
            .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 2, .pQueuePriorities = priorities};
        auto vk12 = VkPhysicalDeviceVulkan12Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .timelineSemaphore = VK_TRUE};
        auto const device_info = VkDeviceCreateInfo{
            .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &vk12, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info};
        check(vkCreateDevice(gpu, &device_info, nullptr, &vk_device) == VK_SUCCESS, "vkCreateDevice");
        VkQueue wait_queue = VK_NULL_HANDLE;
        VkQueue signal_queue = VK_NULL_HANDLE;
        vkGetDeviceQueue(vk_device, 0, 0, &wait_queue);
        vkGetDeviceQueue(vk_device, 0, 1, &signal_queue);

        auto type_info = VkSemaphoreTypeCreateInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
        auto const sem_info = VkSemaphoreCreateInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type_info};
        static VkSemaphore timeline = VK_NULL_HANDLE;
        check(vkCreateSemaphore(vk_device, &sem_info, nullptr, &timeline) == VK_SUCCESS, "vkCreateSemaphore");
        static uint64_t const one = 1;

        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (o.work)
        {
            auto const pool_info = VkCommandPoolCreateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0};
            VkCommandPool pool = VK_NULL_HANDLE;
            check(vkCreateCommandPool(vk_device, &pool_info, nullptr, &pool) == VK_SUCCESS, "vkCreateCommandPool");
            auto const alloc = VkCommandBufferAllocateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                                           .commandPool = pool,
                                                           .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
                                                           .commandBufferCount = 1};
            check(vkAllocateCommandBuffers(vk_device, &alloc, &cmd) == VK_SUCCESS, "vkAllocateCommandBuffers");
            auto const buffer_info = VkBufferCreateInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 256, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
            VkBuffer buffer = VK_NULL_HANDLE;
            check(vkCreateBuffer(vk_device, &buffer_info, nullptr, &buffer) == VK_SUCCESS, "vkCreateBuffer");
            auto req = VkMemoryRequirements{};
            vkGetBufferMemoryRequirements(vk_device, buffer, &req);
            auto type = 0u;
            while (!(req.memoryTypeBits & (1u << type)))
                ++type;
            auto const mem_info = VkMemoryAllocateInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type};
            VkDeviceMemory memory = VK_NULL_HANDLE;
            check(vkAllocateMemory(vk_device, &mem_info, nullptr, &memory) == VK_SUCCESS, "vkAllocateMemory");
            check(vkBindBufferMemory(vk_device, buffer, memory, 0) == VK_SUCCESS, "vkBindBufferMemory");
            auto const begin = VkCommandBufferBeginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            check(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS, "vkBeginCommandBuffer");
            vkCmdFillBuffer(cmd, buffer, 0, 256, 7);
            check(vkEndCommandBuffer(cmd) == VK_SUCCESS, "vkEndCommandBuffer");
        }
        static auto const stage = VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        auto const wait_values = VkTimelineSemaphoreSubmitInfo{
            .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &one};
        auto const wait_submit = VkSubmitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                              .pNext = &wait_values,
                                              .waitSemaphoreCount = 1,
                                              .pWaitSemaphores = &timeline,
                                              .pWaitDstStageMask = &stage,
                                              .commandBufferCount = cmd != VK_NULL_HANDLE ? 1u : 0u,
                                              .pCommandBuffers = &cmd};
        check(vkQueueSubmit(wait_queue, 1, &wait_submit, VK_NULL_HANDLE) == VK_SUCCESS, "vkQueueSubmit(wait)");
        step("vulkan wait queued");
        signal = [signal_queue]
        {
            auto const signal_values = VkTimelineSemaphoreSubmitInfo{
                .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &one};
            auto const signal_submit = VkSubmitInfo{
                .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &signal_values, .signalSemaphoreCount = 1, .pSignalSemaphores = &timeline};
            check(vkQueueSubmit(signal_queue, 1, &signal_submit, VK_NULL_HANDLE) == VK_SUCCESS, "vkQueueSubmit(signal)");
        };
    }
    else
    {
        check(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&dx_device))), "D3D12CreateDevice");
        auto const queue_desc = D3D12_COMMAND_QUEUE_DESC{.Type = D3D12_COMMAND_LIST_TYPE_DIRECT};
        static ComPtr<ID3D12CommandQueue> wait_queue;
        static ComPtr<ID3D12CommandQueue> signal_queue;
        check(SUCCEEDED(dx_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&wait_queue))), "CreateCommandQueue(wait)");
        check(SUCCEEDED(dx_device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&signal_queue))), "CreateCommandQueue(signal)");
        static ComPtr<ID3D12Fence> fence;
        check(SUCCEEDED(dx_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))), "CreateFence");
        check(SUCCEEDED(wait_queue->Wait(fence.Get(), 1)), "ID3D12CommandQueue::Wait");
        if (o.work)
        {
            static ComPtr<ID3D12CommandAllocator> allocator;
            static ComPtr<ID3D12GraphicsCommandList> list;
            check(SUCCEEDED(dx_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))), "CreateCommandAllocator");
            check(SUCCEEDED(dx_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))),
                  "CreateCommandList");
            static auto const src = dx_buffer(dx_device.Get(), 256);
            static auto const dst = dx_buffer(dx_device.Get(), 256);
            list->CopyBufferRegion(dst.Get(), 0, src.Get(), 0, 256);
            check(SUCCEEDED(list->Close()), "Close");
            ID3D12CommandList* lists[] = {list.Get()};
            wait_queue->ExecuteCommandLists(1, lists);
        }
        step("d3d12 wait queued");
        signal = [] { check(SUCCEEDED(signal_queue->Signal(fence.Get(), 1)), "ID3D12CommandQueue::Signal"); };
    }

    // Reports which step never finished, then leaves without joining: a joined thread stuck in the driver would hang the report too.
    auto watchdog = std::thread(
        [&]
        {
            auto const until = std::chrono::steady_clock::now() + std::chrono::seconds(o.timeout_secs);
            while (std::chrono::steady_clock::now() < until)
            {
                if ((o.create == "none" || g_created) && g_signalled)
                    return;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            std::printf("HUNG after %d s: created=%d, signal returned=%d\n", o.timeout_secs, int(g_created.load()), int(g_signalled.load()));
            std::fflush(stdout);
            std::quick_exit(1);
        });

    // --- the other API creates something while the wait is pending -----------------------------------------------
    auto creator = std::thread(
        [&]
        {
            if (o.create == "none")
                return;
            step(("creating: " + o.create).c_str());
            if (o.create == "dx-device")
            {
                ComPtr<ID3D12Device> device;
                check(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))), "D3D12CreateDevice(second)");
            }
            else if (o.create == "vk-instance")
            {
                VkInstance second = VK_NULL_HANDLE;
                check(vkCreateInstance(&g_instance_info, nullptr, &second) == VK_SUCCESS, "vkCreateInstance(second)");
                vkDestroyInstance(second, nullptr);
            }
            else if (o.create == "vk-device")
            {
                auto const priority = 1.0f;
                auto const queue_info = VkDeviceQueueCreateInfo{
                    .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 1, .pQueuePriorities = &priority};
                auto const device_info = VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info};
                VkDevice device = VK_NULL_HANDLE;
                check(vkCreateDevice(gpu, &device_info, nullptr, &device) == VK_SUCCESS, "vkCreateDevice(second)");
                vkDestroyDevice(device, nullptr);
            }
            else
                check(false, "--create dx-device|vk-instance|vk-device|none");
            g_created = true;
            step("created");
        });

    // --- release the wait ----------------------------------------------------------------------------------------
    std::this_thread::sleep_for(std::chrono::milliseconds(o.delay_ms));
    signal();
    g_signalled = true;
    step("signal returned");

    creator.join();
    watchdog.join();
    std::printf("ok\n");
    return 0;
}

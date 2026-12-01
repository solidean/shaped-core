// vkCreateInstance against a pending wait-before-signal with work behind it, with nothing of shaped-core.
//
// Device A queues a submission that waits on a timeline value nobody has signalled yet, and carries one buffer fill.
// A second thread then creates a Vulkan instance, and after a delay the main thread signals the value from a second queue.
// On the affected driver vkCreateInstance never returns, and neither does the signalling vkQueueSubmit.
//
//     repro.exe [--device N] [--no-work] [--no-create] [--signal-first] [--delay ms] [--timeout s] [--list]
//
// --device N      the physical device device A is made on, in the loader's order (default 0)
// --no-work       the waiting submission carries no command buffer (a control)
// --no-create     nobody creates the second instance (a control)
// --signal-first  the signal is submitted before the second instance is created (a control)
// --list          prints the physical devices and exits
//
// Exit 0: every step finished.
// Exit 1: a step never finished within --timeout, reported before quick_exit.
// Exit 2: setup failed.
// Once a thread is stuck in the kernel the process cannot exit at all, which run.py reports as HUNG.

#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace
{
struct options
{
    int device = 0;
    bool work = true;
    bool create = true;
    bool signal_first = false;
    bool list = false;
    int delay_ms = 3000;
    int timeout_secs = 15;
};

options parse(int argc, char** argv)
{
    auto o = options();
    for (auto i = 1; i < argc; ++i)
    {
        auto const a = std::string(argv[i]);
        auto next = [&] { return i + 1 < argc ? std::atoi(argv[++i]) : 0; };
        if (a == "--device")
            o.device = next();
        else if (a == "--no-work")
            o.work = false;
        else if (a == "--no-create")
            o.create = false;
        else if (a == "--signal-first")
            o.signal_first = true;
        else if (a == "--list")
            o.list = true;
        else if (a == "--delay")
            o.delay_ms = next();
        else if (a == "--timeout")
            o.timeout_secs = next();
    }
    return o;
}

auto const g_start = std::chrono::steady_clock::now();

double ms()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - g_start).count();
}

void step(char const* what)
{
    std::printf("[%7.0f ms] %s\n", ms(), what);
    std::fflush(stdout);
}

void check(VkResult r, char const* what)
{
    if (r != VK_SUCCESS)
    {
        std::printf("%s failed: %d\n", what, int(r));
        std::fflush(stdout);
        std::exit(2);
    }
}

std::atomic<bool> g_created = false;
std::atomic<bool> g_signalled = false;
} // namespace

int main(int argc, char** argv)
{
    auto const o = parse(argc, argv);

    auto const app = VkApplicationInfo{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    auto const instance_info = VkInstanceCreateInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VkInstance instance = VK_NULL_HANDLE;
    check(vkCreateInstance(&instance_info, nullptr, &instance), "vkCreateInstance");

    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    auto physical = std::vector<VkPhysicalDevice>(count);
    vkEnumeratePhysicalDevices(instance, &count, physical.data());
    if (o.list)
    {
        for (auto i = 0u; i < count; ++i)
        {
            auto props = VkPhysicalDeviceProperties{};
            vkGetPhysicalDeviceProperties(physical[i], &props);
            std::printf("%u vendor=%04x api=%u.%u.%u driver=0x%x %s\n", i, props.vendorID, VK_API_VERSION_MAJOR(props.apiVersion),
                        VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion,
                        props.deviceName);
        }
        return 0;
    }
    if (o.device < 0 || uint32_t(o.device) >= count)
    {
        std::printf("no device %d (have %u)\n", o.device, count);
        return 2;
    }
    auto const gpu = physical[o.device];
    auto props = VkPhysicalDeviceProperties{};
    vkGetPhysicalDeviceProperties(gpu, &props);
    std::printf("device %d: %s (driver 0x%x)\n", o.device, props.deviceName, props.driverVersion);

    // Two queues of family 0, universal on every desktop driver: one waits, the other signals.
    // A signal behind the wait on one queue could never run, since a queue executes in order.
    float const priorities[] = {1.0f, 1.0f};
    auto const queue_info = VkDeviceQueueCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = 0, .queueCount = 2, .pQueuePriorities = priorities};
    auto vk12 = VkPhysicalDeviceVulkan12Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .timelineSemaphore = VK_TRUE};
    auto const device_info = VkDeviceCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &vk12, .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue_info};
    VkDevice device = VK_NULL_HANDLE;
    check(vkCreateDevice(gpu, &device_info, nullptr, &device), "vkCreateDevice");
    VkQueue wait_queue = VK_NULL_HANDLE;
    VkQueue signal_queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, 0, 0, &wait_queue);
    vkGetDeviceQueue(device, 0, 1, &signal_queue);

    auto type_info = VkSemaphoreTypeCreateInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    auto const sem_info = VkSemaphoreCreateInfo{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type_info};
    VkSemaphore timeline = VK_NULL_HANDLE;
    check(vkCreateSemaphore(device, &sem_info, nullptr, &timeline), "vkCreateSemaphore");
    uint64_t const one = 1;

    // The work behind the wait: one fill of a small buffer, which is what turns the wait into one the driver blocks on.
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (o.work)
    {
        auto const pool_info = VkCommandPoolCreateInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = 0};
        VkCommandPool pool = VK_NULL_HANDLE;
        check(vkCreateCommandPool(device, &pool_info, nullptr, &pool), "vkCreateCommandPool");
        auto const alloc = VkCommandBufferAllocateInfo{
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
        check(vkAllocateCommandBuffers(device, &alloc, &cmd), "vkAllocateCommandBuffers");
        auto const buffer_info = VkBufferCreateInfo{.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 256, .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VkBuffer buffer = VK_NULL_HANDLE;
        check(vkCreateBuffer(device, &buffer_info, nullptr, &buffer), "vkCreateBuffer");
        auto req = VkMemoryRequirements{};
        vkGetBufferMemoryRequirements(device, buffer, &req);
        auto type = 0u;
        while (!(req.memoryTypeBits & (1u << type)))
            ++type;
        auto const mem_info = VkMemoryAllocateInfo{.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type};
        VkDeviceMemory memory = VK_NULL_HANDLE;
        check(vkAllocateMemory(device, &mem_info, nullptr, &memory), "vkAllocateMemory");
        check(vkBindBufferMemory(device, buffer, memory, 0), "vkBindBufferMemory");
        auto const begin = VkCommandBufferBeginInfo{.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        check(vkBeginCommandBuffer(cmd, &begin), "vkBeginCommandBuffer");
        vkCmdFillBuffer(cmd, buffer, 0, 256, 7);
        check(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    }

    // The pending wait: the submission cannot start until `timeline` reaches 1, which nothing has signalled.
    auto const stage = VkPipelineStageFlags(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    auto const wait_values = VkTimelineSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &one};
    auto const wait_submit = VkSubmitInfo{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                                          .pNext = &wait_values,
                                          .waitSemaphoreCount = 1,
                                          .pWaitSemaphores = &timeline,
                                          .pWaitDstStageMask = &stage,
                                          .commandBufferCount = cmd != VK_NULL_HANDLE ? 1u : 0u,
                                          .pCommandBuffers = &cmd};
    check(vkQueueSubmit(wait_queue, 1, &wait_submit, VK_NULL_HANDLE), "vkQueueSubmit(wait)");

    auto const signal = [&]
    {
        auto const signal_values = VkTimelineSemaphoreSubmitInfo{
            .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, .signalSemaphoreValueCount = 1, .pSignalSemaphoreValues = &one};
        auto const signal_submit = VkSubmitInfo{
            .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &signal_values, .signalSemaphoreCount = 1, .pSignalSemaphores = &timeline};
        check(vkQueueSubmit(signal_queue, 1, &signal_submit, VK_NULL_HANDLE), "vkQueueSubmit(signal)");
        g_signalled = true;
        step("signal submitted");
    };

    // Reports which step never finished, then leaves without joining: a joined thread stuck in the driver would hang the report too.
    auto watchdog = std::thread(
        [&]
        {
            auto const until = std::chrono::steady_clock::now() + std::chrono::seconds(o.timeout_secs);
            while (std::chrono::steady_clock::now() < until)
            {
                if ((!o.create || g_created) && g_signalled)
                    return;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            std::printf("HUNG after %d s: instance created=%d, signal submitted=%d\n", o.timeout_secs, int(g_created.load()),
                        int(g_signalled.load()));
            std::fflush(stdout);
            std::quick_exit(1);
        });

    if (o.signal_first)
        signal();

    auto creator = std::thread(
        [&]
        {
            if (!o.create)
                return;
            step("creating a second instance");
            VkInstance second = VK_NULL_HANDLE;
            check(vkCreateInstance(&instance_info, nullptr, &second), "vkCreateInstance(second)");
            g_created = true;
            step("second instance created");
            vkDestroyInstance(second, nullptr);
        });

    if (!o.signal_first)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(o.delay_ms));
        signal();
    }

    creator.join();
    watchdog.join();
    vkDeviceWaitIdle(device);
    std::printf("ok\n");
    return 0;
}

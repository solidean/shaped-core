// Creates one compute pipeline from a SPIR-V module on one vulkan device, and nothing else: no buffer, no dispatch.
//
//     repro.exe --spirv <module.spv> --entry <name> --bindings <set:binding:count,...> [--descriptor-buffer]
//               [--vendor <hex PCI id>] [--name <part of the device name>]
//
// Every binding is a storage buffer, `count` of them an array; --descriptor-buffer creates the layouts and the pipeline
// for VK_EXT_descriptor_buffer.
// Prints the device, then "created" once vkCreateComputePipelines returns; a crash inside the driver ends the process
// before that line, which is what run.py looks for.

#define _CRT_SECURE_NO_WARNINGS
#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#define CHECK_VK(expr)                                                              \
    do                                                                              \
    {                                                                               \
        if (VkResult r_ = (expr); r_ != VK_SUCCESS)                                 \
        {                                                                           \
            std::printf("FAILED: %s returned %d (line %d)\n", #expr, r_, __LINE__); \
            std::exit(2);                                                           \
        }                                                                           \
    } while (0)

namespace
{
struct binding_t
{
    uint32_t set = 0;
    uint32_t binding = 0;
    uint32_t count = 1;
};

std::vector<uint32_t> read_words(char const* path)
{
    auto* const file = std::fopen(path, "rb");
    if (file == nullptr)
    {
        std::printf("FAILED: cannot open %s\n", path);
        std::exit(2);
    }
    std::fseek(file, 0, SEEK_END);
    auto const size = std::ftell(file);
    std::fseek(file, 0, SEEK_SET);
    auto words = std::vector<uint32_t>(size_t(size) / 4);
    if (std::fread(words.data(), 4, words.size(), file) != words.size())
    {
        std::printf("FAILED: cannot read %s\n", path);
        std::exit(2);
    }
    std::fclose(file);
    return words;
}

std::vector<binding_t> parse_bindings(char const* text)
{
    auto out = std::vector<binding_t>();
    auto rest = std::string(text);
    while (!rest.empty())
    {
        auto const comma = rest.find(',');
        auto const item = rest.substr(0, comma);
        auto b = binding_t{};
        if (std::sscanf(item.c_str(), "%u:%u:%u", &b.set, &b.binding, &b.count) != 3)
        {
            std::printf("FAILED: a binding is set:binding:count, not '%s'\n", item.c_str());
            std::exit(2);
        }
        out.push_back(b);
        rest = comma == std::string::npos ? std::string() : rest.substr(comma + 1);
    }
    return out;
}
} // namespace

int main(int argc, char** argv)
{
    char const* spirv = nullptr;
    char const* entry = "main";
    char const* bindings_text = "";
    auto descriptor_buffer = false;
    auto vendor = uint32_t(0);
    char const* name = nullptr;
    for (auto i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--spirv") == 0 && i + 1 < argc)
            spirv = argv[++i];
        else if (std::strcmp(argv[i], "--entry") == 0 && i + 1 < argc)
            entry = argv[++i];
        else if (std::strcmp(argv[i], "--bindings") == 0 && i + 1 < argc)
            bindings_text = argv[++i];
        else if (std::strcmp(argv[i], "--descriptor-buffer") == 0)
            descriptor_buffer = true;
        else if (std::strcmp(argv[i], "--vendor") == 0 && i + 1 < argc)
            vendor = uint32_t(std::strtoul(argv[++i], nullptr, 16));
        else if (std::strcmp(argv[i], "--name") == 0 && i + 1 < argc)
            name = argv[++i];
    }
    if (spirv == nullptr)
    {
        std::printf("FAILED: --spirv is required\n");
        return 2;
    }

    auto const app = VkApplicationInfo{.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    auto const instance_info = VkInstanceCreateInfo{.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    auto instance = VkInstance{};
    CHECK_VK(vkCreateInstance(&instance_info, nullptr, &instance));

    auto count = uint32_t(0);
    CHECK_VK(vkEnumeratePhysicalDevices(instance, &count, nullptr));
    auto devices = std::vector<VkPhysicalDevice>(count);
    CHECK_VK(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
    auto physical = VkPhysicalDevice{};
    auto properties = VkPhysicalDeviceProperties{};
    for (auto const d : devices)
    {
        vkGetPhysicalDeviceProperties(d, &properties);
        auto const by_vendor = vendor != 0 ? properties.vendorID == vendor : properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
        if (by_vendor && (name == nullptr || std::strstr(properties.deviceName, name) != nullptr))
        {
            physical = d;
            break;
        }
    }
    if (physical == VK_NULL_HANDLE)
    {
        std::printf("FAILED: no matching device\n");
        return 2;
    }
    auto driver = VkPhysicalDeviceDriverProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    auto properties2 = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    vkGetPhysicalDeviceProperties2(physical, &properties2);
    std::printf("device: %s, driver %s %s\n", properties.deviceName, driver.driverName, driver.driverInfo);
    std::fflush(stdout);

    auto family = uint32_t(0);
    auto const priority = 1.0f;
    auto const queue = VkDeviceQueueCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                               .queueFamilyIndex = family,
                                               .queueCount = 1,
                                               .pQueuePriorities = &priority};
    auto buffer_features = VkPhysicalDeviceDescriptorBufferFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT, .descriptorBuffer = VK_TRUE};
    auto features12 = VkPhysicalDeviceVulkan12Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                       .pNext = descriptor_buffer ? &buffer_features : nullptr,
                                                       .descriptorIndexing = VK_TRUE,
                                                       .shaderStorageBufferArrayNonUniformIndexing = VK_TRUE,
                                                       .bufferDeviceAddress = VK_TRUE};
    char const* const extensions[] = {VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME};
    auto const device_info = VkDeviceCreateInfo{.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                                                .pNext = &features12,
                                                .queueCreateInfoCount = 1,
                                                .pQueueCreateInfos = &queue,
                                                .enabledExtensionCount = descriptor_buffer ? 1u : 0u,
                                                .ppEnabledExtensionNames = extensions};
    auto device = VkDevice{};
    CHECK_VK(vkCreateDevice(physical, &device_info, nullptr, &device));

    // one set layout per set number, each holding its storage-buffer bindings
    auto per_set = std::map<uint32_t, std::vector<VkDescriptorSetLayoutBinding>>();
    for (auto const& b : parse_bindings(bindings_text))
        per_set[b.set].push_back({.binding = b.binding,
                                  .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                                  .descriptorCount = b.count,
                                  .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT});
    auto set_layouts = std::vector<VkDescriptorSetLayout>();
    auto const highest = per_set.empty() ? 0u : per_set.rbegin()->first;
    for (auto s = uint32_t(0); s <= highest && !per_set.empty(); ++s)
    {
        auto const& list = per_set[s];
        auto const info = VkDescriptorSetLayoutCreateInfo{
            .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
            .flags = descriptor_buffer ? VkDescriptorSetLayoutCreateFlags(VK_DESCRIPTOR_SET_LAYOUT_CREATE_DESCRIPTOR_BUFFER_BIT_EXT) : 0u,
            .bindingCount = uint32_t(list.size()),
            .pBindings = list.data()};
        auto layout = VkDescriptorSetLayout{};
        CHECK_VK(vkCreateDescriptorSetLayout(device, &info, nullptr, &layout));
        set_layouts.push_back(layout);
    }
    auto const layout_info = VkPipelineLayoutCreateInfo{.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
                                                        .setLayoutCount = uint32_t(set_layouts.size()),
                                                        .pSetLayouts = set_layouts.data()};
    auto pipeline_layout = VkPipelineLayout{};
    CHECK_VK(vkCreatePipelineLayout(device, &layout_info, nullptr, &pipeline_layout));

    auto const words = read_words(spirv);
    auto const module_info = VkShaderModuleCreateInfo{.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                                      .codeSize = words.size() * 4,
                                                      .pCode = words.data()};
    auto module = VkShaderModule{};
    CHECK_VK(vkCreateShaderModule(device, &module_info, nullptr, &module));

    auto const pipeline_info = VkComputePipelineCreateInfo{
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .flags = descriptor_buffer ? VkPipelineCreateFlags(VK_PIPELINE_CREATE_DESCRIPTOR_BUFFER_BIT_EXT) : 0u,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                  .stage = VK_SHADER_STAGE_COMPUTE_BIT,
                  .module = module,
                  .pName = entry},
        .layout = pipeline_layout};
    auto pipeline = VkPipeline{};
    CHECK_VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, nullptr, &pipeline));
    std::printf("created\n");

    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyShaderModule(device, module, nullptr);
    vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
    for (auto const l : set_layouts)
        vkDestroyDescriptorSetLayout(device, l, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    return 0;
}

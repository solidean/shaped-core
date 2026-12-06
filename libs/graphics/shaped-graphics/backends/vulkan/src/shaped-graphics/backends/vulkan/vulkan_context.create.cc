// vulkan context bring-up: optional validation, instance, physical-device selection, logical device + graphics queue.
// Split off from the other vulkan_context bodies because it grows with every device feature opted into.

#include <clean-core/common/log.hh>
#include <clean-core/common/utility.hh> // CC_DEFER
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/print.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/context/gpu_selector.hh>
#include <shaped-graphics/context/impl/forward_waits.hh>
#include <shaped-graphics/context/native_debug_info.hh>


namespace sg::backend::vulkan
{
namespace
{
char const* const k_validation_layer = "VK_LAYER_KHRONOS_validation";

// Validation messages routed to stderr.
// Runs on whatever thread the loader raises the message from.
// Always returns VK_FALSE — never aborts the offending call.
VKAPI_ATTR VkBool32 VKAPI_CALL debug_messenger_callback(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                        VkDebugUtilsMessageTypeFlagsEXT types,
                                                        VkDebugUtilsMessengerCallbackDataEXT const* data,
                                                        void* user_data)
{
    auto mapped = vulkan_message_severity::verbose;
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        mapped = vulkan_message_severity::error;
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        mapped = vulkan_message_severity::warning;
    else if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
        mapped = vulkan_message_severity::info;

    // The loader speaks for software installed on the machine — an implicit layer such as a screen recorder's hook
    // announcing an older API version — which no code of ours can act on.
    // Such a message is GENERAL-typed and carries no validation id, where the Khronos layer's carry VUID- or UNASSIGNED-.
    auto const id = cc::string_view(data->pMessageIdName != nullptr ? data->pMessageIdName : "");
    auto const is_loader_notice
        = (types & (VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT)) == 0
       && !id.starts_with("VUID-") && !id.starts_with("UNASSIGNED-");
    if (is_loader_notice && mapped == vulkan_message_severity::warning)
        mapped = vulkan_message_severity::info;

    // The messenger created alongside the instance carries no context yet, so its create-time messages go to the log.
    // The standalone one created after the context carries it, which is what lets a test fail on a validation message.
    if (auto* const ctx = static_cast<vulkan_context*>(user_data); ctx != nullptr)
    {
        // Errors also go on the deferred channel, so an application draining ctx.take_pending_errors() once a frame
        // sees them without installing a callback of its own.
        // Errors only: a warning is not a failure, and a channel that carries both stops being worth draining.
        if (mapped == vulkan_message_severity::error)
            ctx->report_device_error({.kind = sg::device_error_kind::validation, .message = cc::string(data->pMessage)});
        ctx->dispatch_validation_message(mapped, cc::string_view(data->pMessage));
    }
    else if (mapped == vulkan_message_severity::error)
        CC_LOG_ERROR("validation: {}", data->pMessage);
    else if (mapped == vulkan_message_severity::warning)
        CC_LOG_WARNING("validation: {}", data->pMessage);
    else if (mapped == vulkan_message_severity::info)
        CC_LOG_INFO("validation: {}", data->pMessage);
    else
        CC_LOG_DEBUG("validation: {}", data->pMessage);
    return VK_FALSE;
}

// Shared by the instance pNext (to catch create/destroy-time messages) and the standalone messenger.
VkDebugUtilsMessengerCreateInfoEXT make_debug_messenger_info()
{
    return VkDebugUtilsMessengerCreateInfoEXT{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
        .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT //
                         | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
        .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |    //
                       VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | //
                       VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
        .pfnUserCallback = &debug_messenger_callback,
    };
}

bool validation_layer_available()
{
    uint32_t count = 0;
    vkEnumerateInstanceLayerProperties(&count, nullptr);
    auto layers = cc::vector<VkLayerProperties>::create_uninitialized(count);
    vkEnumerateInstanceLayerProperties(&count, layers.data());
    for (auto const& l : layers)
        if (cc::string_view(l.layerName) == k_validation_layer)
            return true;
    return false;
}

// Whether `layer` offers `name` as an instance extension; a null layer asks the loader itself.
// The layer form is what finds an extension a layer implements rather than the driver — VK_EXT_validation_features
// is only ever listed under the validation layer.
bool instance_extension_available(cc::string_view name, char const* layer = nullptr)
{
    uint32_t count = 0;
    vkEnumerateInstanceExtensionProperties(layer, &count, nullptr);
    auto exts = cc::vector<VkExtensionProperties>::create_uninitialized(count);
    vkEnumerateInstanceExtensionProperties(layer, &count, exts.data());
    for (auto const& e : exts)
        if (cc::string_view(e.extensionName) == name)
            return true;
    return false;
}

bool debug_utils_extension_available()
{
    return instance_extension_available(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
}

// First queue family with graphics support, or false if the device has none.
bool find_graphics_queue_family(VkPhysicalDevice dev, u32& out_index)
{
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, nullptr);
    auto families = cc::vector<VkQueueFamilyProperties>::create_uninitialized(count);
    vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, families.data());
    for (uint32_t i = 0; i < count; ++i)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
        {
            out_index = i;
            return true;
        }
    return false;
}

/// The family async transfers should run on, and how many queues it can give.
///
/// **Two queues come first**: a family that gives upload and download a queue each wins over one that cannot.
/// Sharing one is not merely slower: a queue runs its submissions in order, so a download waiting on graphics work
/// holds an upload queued behind it, and graphics work waiting on that upload closes a cycle no submission can break.
/// Among families that give as many, a transfer family with no graphics or compute wins, a real DMA engine;
/// then any non-graphics family that can transfer, then the graphics family itself.
/// Where there is no transfer family at all, both share the graphics queue and async transfer is asynchronous only in the CPU sense.
/// Reporting which case applies is what keeps a surprise-free timing story: see vulkan_context::has_dedicated_transfer_queue.
///
/// **A family must copy any texel region**, a minImageTransferGranularity of 1×1×1, since an upload names arbitrary rows.
/// AMD's DMA family has reported 16×16×8 on some drivers and a single queue on others.
/// A graphics or compute family always reports 1×1×1, so excluding a coarser one still leaves a family to take.
u32 find_transfer_queue_family(VkPhysicalDevice dev, u32 graphics_family, u32& out_queue_count)
{
    uint32_t count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, nullptr);
    auto families = cc::vector<VkQueueFamilyProperties>::create_uninitialized(count);
    vkGetPhysicalDeviceQueueFamilyProperties(dev, &count, families.data());

    auto const can_transfer = [&](uint32_t i)
    {
        // A graphics or compute family transfers implicitly, whether or not it sets the bit.
        auto const g = families[i].minImageTransferGranularity;
        return (families[i].queueFlags & (VK_QUEUE_TRANSFER_BIT | VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != 0
            && g.width == 1 && g.height == 1 && g.depth == 1;
    };
    // The graphics family keeps one queue for rendering, so async transfer only gets what is left over.
    auto const transfer_queues = [&](uint32_t i)
    {
        auto const n = families[i].queueCount - (i == graphics_family ? 1u : 0u);
        return n < 2 ? n : 2u;
    };
    auto const kind_rank = [&](uint32_t i)
    {
        if (i == graphics_family)
            return 0;
        return (families[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == 0 ? 2 : 1;
    };

    auto best = graphics_family;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (i == graphics_family || !can_transfer(i))
            continue;
        auto const q = transfer_queues(i);
        auto const best_q = transfer_queues(best);
        if (q > best_q || (q == best_q && kind_rank(i) > kind_rank(best)))
            best = i;
    }

    out_queue_count = families[best].queueCount;
    return best;
}

// Even `unsuitable` beats no device at all, so a lone less-ideal device is still picked.
// `prefer_software` lifts CPU devices (lavapipe) to the top; otherwise a discrete GPU wins and CPU comes last.
int device_type_rank(VkPhysicalDeviceType type, bool prefer_software)
{
    // Selection tiers; higher wins.
    enum : int
    {
        unsuitable = 0,
        acceptable = 1,
        good = 2,
        ideal = 3,
    };

    if (prefer_software)
    {
        // A CPU device is ideal; a discrete GPU is an acceptable fallback; everything else unsuitable.
        switch (type)
        {
        case VK_PHYSICAL_DEVICE_TYPE_CPU:
            return ideal;
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
            return acceptable;
        default:
            return unsuitable;
        }
    }

    // Discrete GPU is ideal, then integrated, then virtual; CPU / other last.
    switch (type)
    {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return ideal;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return good;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        return acceptable;
    default: // CPU / OTHER
        return unsuitable;
    }
}

struct selected_physical_device
{
    VkPhysicalDevice device;
    u32 queue_family;
};

cc::string_view missing_floor_capability(VkPhysicalDevice dev);

// Highest-ranked physical device that exposes a graphics queue, meets sg's floor and that `selector` asks for
// (sg::gpu_selector_matches), or nullopt if none qualifies.
// A CPU device ignores the selector, since it is the software fallback rather than a GPU anyone names.
// A device below the floor is passed over rather than picked and refused, so a better-ranked old GPU never hides a
// usable one; `refusal` says why the first such device was passed over, and stays empty where none was.
cc::optional<selected_physical_device> pick_physical_device(VkInstance instance,
                                                            bool prefer_software,
                                                            cc::string_view selector,
                                                            cc::string& refusal)
{
    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance, &device_count, nullptr);
    auto devices = cc::vector<VkPhysicalDevice>::create_uninitialized(device_count);
    vkEnumeratePhysicalDevices(instance, &device_count, devices.data());

    cc::optional<selected_physical_device> best;
    int best_rank = -1;
    for (auto device : devices)
    {
        u32 family = 0;
        if (!find_graphics_queue_family(device, family))
            continue;

        VkPhysicalDeviceProperties props = {};
        vkGetPhysicalDeviceProperties(device, &props);
        if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU
            && !sg::gpu_selector_matches(selector, props.vendorID, cc::string_view(props.deviceName)))
            continue;
        if (auto const missing = missing_floor_capability(device); !missing.empty())
        {
            if (refusal.empty())
                refusal = cc::format("'{}' does not support {}", cc::string_view(props.deviceName), missing);
            continue;
        }
        int const rank = device_type_rank(props.deviceType, prefer_software);
        if (rank > best_rank)
        {
            best_rank = rank;
            best = selected_physical_device{.device = device, .queue_family = family};
        }
    }
    return best;
}

// Every physical device's name, for an error that says what a selector could have matched.
cc::string physical_device_names(VkInstance instance)
{
    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance, &device_count, nullptr);
    auto devices = cc::vector<VkPhysicalDevice>::create_uninitialized(device_count);
    vkEnumeratePhysicalDevices(instance, &device_count, devices.data());
    auto names = cc::string();
    for (auto device : devices)
    {
        VkPhysicalDeviceProperties props = {};
        vkGetPhysicalDeviceProperties(device, &props);
        names += names.empty() ? "" : ", ";
        names += cc::string_view(props.deviceName);
    }
    return names.empty() ? cc::string("none") : names;
}

// The device a caller chose, with its graphics family, or nullopt where it chose none or one with no graphics queue.
cc::optional<selected_physical_device> chosen_physical_device(VkPhysicalDevice device)
{
    u32 family = 0;
    if (device == VK_NULL_HANDLE || !find_graphics_queue_family(device, family))
        return {};
    return selected_physical_device{.device = device, .queue_family = family};
}

void log_adapter(sg::adapter_info const& info)
{
    CC_LOG_INFO("vulkan context on '{}', {} {} (driver {})", info.name, info.driver_name, info.driver_info,
                info.driver_version);
}

// Appends each name of `extra` that `enabled` does not hold yet, terminated in place so `enabled` can point into it.
// `extra` must not change while `enabled` is in use.
// Returns the first name `available` refuses, or an empty view where every one was appended.
template <class Available>
cc::string_view append_extra_extensions(cc::vector<char const*>& enabled,
                                        cc::vector<cc::string>& extra,
                                        Available&& available)
{
    for (auto& name : extra)
    {
        auto const* const terminated = name.c_str_materialize();
        auto already_enabled = false;
        for (auto const* e : enabled)
            if (cc::string_view(e) == cc::string_view(terminated))
                already_enabled = true;
        if (already_enabled)
            continue;
        if (!available(terminated))
            return name;
        enabled.push_back(terminated);
    }
    return {};
}

/// What vulkan says about the physical device that was picked.
///
/// `driverVersion` is vendor-encoded and vulkan defines no portable decomposition, so it is recorded as the raw
/// number — which is enough for the only thing sg::adapter_info promises about it, equality.
sg::adapter_info describe_adapter(VkPhysicalDevice device)
{
    VkPhysicalDeviceProperties props = {};
    vkGetPhysicalDeviceProperties(device, &props);

    auto info = sg::adapter_info();
    info.name = cc::string(props.deviceName); // a NUL-terminated char array, not length-prefixed
    info.vendor_id = u32(props.vendorID);
    info.device_id = u32(props.deviceID);
    info.driver_version = cc::format("{}", props.driverVersion);
    info.is_software = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU;
    // NVIDIA packs its release into driverVersion as 10 bits of major and 8 of minor: 621.47 is 621 << 22 | 47 << 14.
    if (info.vendor_id == 0x10de)
        info.release
            = sg::driver_release{.major = props.driverVersion >> 22, .minor = (props.driverVersion >> 14) & 0xFF};

    auto driver = VkPhysicalDeviceDriverProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    auto ids = VkPhysicalDeviceIDProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES, .pNext = &driver};
    auto props2 = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
    vkGetPhysicalDeviceProperties2(device, &props2);
    info.driver_name = cc::string(driver.driverName);
    info.driver_info = cc::string(driver.driverInfo);
    if (ids.deviceLUIDValid == VK_TRUE)
    {
        static_assert(VK_LUID_SIZE == sizeof(u64));
        auto luid = u64(0);
        cc::memcpy(&luid, ids.deviceLUID, sizeof(luid));
        info.luid = luid;
    }

    // Vulkan reports heaps rather than a board size, so the card's memory is the sum of the DEVICE_LOCAL ones.
    // On an integrated GPU every heap is host memory and the sum is 0, which is the honest answer there.
    VkPhysicalDeviceMemoryProperties memory = {};
    vkGetPhysicalDeviceMemoryProperties(device, &memory);

    auto dedicated = i64(0);
    for (u32 i = 0; i < memory.memoryHeapCount; ++i)
        if ((memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0)
            dedicated += i64(memory.memoryHeaps[i].size);
    info.dedicated_video_memory_bytes = dedicated;

    return info;
}

// Every physical device of `instance`.
cc::vector<VkPhysicalDevice> physical_devices(VkInstance instance)
{
    uint32_t device_count = 0;
    vkEnumeratePhysicalDevices(instance, &device_count, nullptr);
    auto devices = cc::vector<VkPhysicalDevice>::create_uninitialized(device_count);
    vkEnumeratePhysicalDevices(instance, &device_count, devices.data());
    return devices;
}

// The device reporting `luid`, or VK_NULL_HANDLE.
VkPhysicalDevice physical_device_with_luid(VkInstance instance, u64 luid)
{
    for (auto device : physical_devices(instance))
        if (describe_adapter(device).luid == luid)
            return device;
    return VK_NULL_HANDLE;
}

void destroy_debug_messenger(VkInstance instance, VkDebugUtilsMessengerEXT messenger)
{
    if (messenger == VK_NULL_HANDLE)
        return;
    auto fn = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
    if (fn)
        fn(instance, messenger, nullptr);
}

// The Vulkan version sg requires of a device, and the floor every feature below is core in.
// Hardcoded rather than probed per capability: a branch taken on nobody's machine is a path nobody exercises,
// so a device under the floor is refused at creation with one legible error instead of degrading silently.
constexpr u32 k_required_api_version = required_api_version;

// Descriptor buffers back the whole bind path: a binding group is a range of plain memory a shader reads through a
// bound address, which is what lets a staging group snapshot by copying bytes rather than re-writing every descriptor.
// Required rather than probed, for the same reason the version floor is — see k_required_api_version.
//
// This is the older spelling of the feature.
// VK_EXT_descriptor_heap supersedes it — vulkan_core.h defines the descriptor-buffer capture-replay bit as an alias of
// the descriptor-heap one — and is where this should end up.
// RADV does not expose descriptor_heap yet, though, and requiring it would mean the backend cannot create a device on
// the machine it is developed on.
constexpr char const* k_descriptor_buffer_extension = VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME;

// What makes an *empty* descriptor writable.
// sg has two of them — a vacant array element, and the null acceleration structure every ray misses — and both are
// contract rather than convenience, so this is required alongside descriptor_buffer rather than probed.
// Without nullDescriptor a zeroed descriptor is undefined rather than empty, and vkGetDescriptorEXT rejects a null
// acceleration-structure address outright.
constexpr char const* k_robustness2_extension = VK_EXT_ROBUSTNESS_2_EXTENSION_NAME;

// The ray-tracing device extensions, which are optional above the floor.
// A device without them still comes up; cmd.raytracing.is_supported() then answers false.
constexpr char const* k_raytracing_extensions[] = {
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
    // Ray query is in the required set rather than probed separately, because DXC emits the RayQueryKHR capability
    // into every ray-tracing SPIR-V module it produces, used or not.
    // So a device without it could not load any shader our own toolchain compiles, which makes "has ray tracing" and
    // "has ray query" the same question for this backend.
    VK_KHR_RAY_QUERY_EXTENSION_NAME,
};

// Whether `dev` advertises every extension in `names`.
bool device_extensions_available(VkPhysicalDevice dev, cc::span<char const* const> names)
{
    u32 count = 0;
    vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, nullptr);
    auto props = cc::vector<VkExtensionProperties>::create_uninitialized(count);
    vkEnumerateDeviceExtensionProperties(dev, nullptr, &count, props.data());

    for (auto const* wanted : names)
    {
        bool found = false;
        for (auto const& p : props)
            if (cc::string_view(p.extensionName) == cc::string_view(wanted))
            {
                found = true;
                break;
            }
        if (!found)
            return false;
    }
    return true;
}

// Whether the device supports timeline semaphores — the epoch system's core sync primitive.
// Core in the 1.2 baseline, but still a feature bit a device may not expose.
// The first thing sg requires that `dev` does not have, or an empty view when it satisfies the floor.
// It names the missing capability, because "this GPU is too old" is not something a caller can act on.
cc::string_view missing_required_capability(VkPhysicalDevice dev)
{
    VkPhysicalDeviceProperties props = {};
    vkGetPhysicalDeviceProperties(dev, &props);
    if (props.apiVersion < k_required_api_version)
        return "Vulkan 1.3";

    VkPhysicalDeviceVulkan13Features vk13 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan12Features vk12
        = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, .pNext = &vk13};
    VkPhysicalDeviceVulkan11Features vk11
        = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, .pNext = &vk12};
    VkPhysicalDeviceFeatures2 features = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &vk11};
    vkGetPhysicalDeviceFeatures2(dev, &features);

    // The epoch system rests on timeline semaphores; barriers on synchronization2; the raster scope on dynamic
    // rendering; bindless arrays on the three descriptor-indexing bits; acceleration structures on device addresses.
    //
    // A read-write binding in a fragment shader is a group sg lets any raster pipeline bind, and Vulkan gates the
    // store behind a core 1.0 feature rather than behind anything the shader declares — so a device without it would
    // take the pipeline and fail validation at the draw.
    if (features.features.fragmentStoresAndAtomics != VK_TRUE)
        return "fragmentStoresAndAtomics";
    // A vertex shader reading SV_VertexID compiles to SPIR-V that declares the DrawParameters capability, since HLSL's
    // id is the index minus the base and Vulkan's VertexIndex is not.
    // So every HLSL vertex shader through DXC needs this, not just one that asks for the base vertex itself.
    if (vk11.shaderDrawParameters != VK_TRUE)
        return "shaderDrawParameters";
    if (vk12.timelineSemaphore != VK_TRUE)
        return "timelineSemaphore";
    if (vk13.synchronization2 != VK_TRUE)
        return "synchronization2";
    if (vk13.dynamicRendering != VK_TRUE)
        return "dynamicRendering";
    if (vk12.runtimeDescriptorArray != VK_TRUE)
        return "runtimeDescriptorArray";
    if (vk12.descriptorBindingPartiallyBound != VK_TRUE)
        return "descriptorBindingPartiallyBound";
    if (vk12.descriptorBindingUpdateUnusedWhilePending != VK_TRUE)
        return "descriptorBindingUpdateUnusedWhilePending";
    if (vk12.bufferDeviceAddress != VK_TRUE)
        return "bufferDeviceAddress";
    // SGL states every offset in GPU memory by its own rule, which Vulkan's relaxed block layout would refuse in places:
    // a member packed into a nested struct's last row, a vector across a row of a buffer's element, a 12-byte stride.
    if (vk12.scalarBlockLayout != VK_TRUE)
        return "scalarBlockLayout";
    return {};
}

// What `dev` lacks of everything sg requires, its required extensions included, or an empty view where it has it all.
cc::string_view missing_floor_capability(VkPhysicalDevice dev)
{
    if (auto const missing = missing_required_capability(dev); !missing.empty())
        return missing;
    for (auto const* name : {k_descriptor_buffer_extension, k_robustness2_extension})
    {
        char const* const names[] = {name};
        if (!device_extensions_available(dev, names))
            return name;
    }
    return {};
}

// The shader features above the floor that sg::feature reports, as the device has them.
// Creation enables each one the device has, so this is also what the context answers.
struct optional_shader_features
{
    VkBool32 shader_float16 = VK_FALSE;
    VkBool32 shader_int16 = VK_FALSE;
    VkBool32 shader_int64 = VK_FALSE;
    VkBool32 shader_float64 = VK_FALSE;
    /// sg::feature::shader_int64_atomics, a buffer's.
    VkBool32 buffer_int64_atomics = VK_FALSE;
    /// sg::feature::shader_shared_int64_atomics, workgroup memory's.
    VkBool32 shared_int64_atomics = VK_FALSE;
    /// sg::feature::unbounded_binding_arrays: a group decides its last binding's count.
    VkBool32 variable_descriptor_count = VK_FALSE;
    VkBool32 storage_buffer_16bit = VK_FALSE;
    VkBool32 uniform_and_storage_buffer_16bit = VK_FALSE;
    /// An HLSL push constant may hold a 16-bit member, which needs this bit; SGL refuses one in an `@inline` binding.
    VkBool32 storage_push_constant_16bit = VK_FALSE;
    /// A subgroup operation over a 16-bit value needs this bit, and SGL has every subgroup operation over 16-bit types.
    VkBool32 subgroup_extended_types = VK_FALSE;
    VkBool32 subgroup_size_control = VK_FALSE;
    /// SPIR-V's `Layer` written by a vertex shader, which DXC declares as `ShaderLayer`.
    VkBool32 shader_output_layer = VK_FALSE;
    /// `vkCmdDrawIndexedIndirectCount`, no shader's, but read from the same 1.2 structure.
    VkBool32 draw_indirect_count = VK_FALSE;
    /// SPIR-V's `ViewportIndex` written by a vertex shader, which DXC declares as `ShaderViewportIndex`.
    VkBool32 shader_output_viewport_index = VK_FALSE;
    /// One draw rendering several views through a rendering's view mask, and SPIR-V's `ViewIndex` that reads which.
    VkBool32 multiview = VK_FALSE;
    /// DXC writes a compute stage's quad operations in a derivative group, linear along one axis or of 2x2 threads.
    /// Both are VK_KHR_compute_shader_derivatives', which creation enables wherever the device has it.
    bool has_compute_derivatives = false;
    VkBool32 compute_derivative_group_linear = VK_FALSE;
    VkBool32 compute_derivative_group_quads = VK_FALSE;
    bool subgroups = false;
    /// The operations in the raygen, closest-hit, miss and callable stages too, which a device with ray-tracing pipelines
    /// needs for `subgroups` (SGL's CHK-568).
    bool subgroups_in_ray_stages = false;
    /// A binding array indexed `nonuniform` (HLSL's `NonUniformResourceIndex`, SGL's `t[nonuniform i]`) declares the capability
    /// of its descriptor kind, which is invalid unless the matching bit is enabled.
    VkBool32 sampled_image_array_non_uniform_indexing = VK_FALSE;
    VkBool32 storage_buffer_array_non_uniform_indexing = VK_FALSE;
    VkBool32 storage_image_array_non_uniform_indexing = VK_FALSE;
    VkBool32 uniform_buffer_array_non_uniform_indexing = VK_FALSE;
    VkPhysicalDeviceVulkan13Properties vk13_properties = {};

    /// A 16-bit type is used in registers and in buffers alike, so each kind needs both storage bits too.
    /// Beside `subgroups` it also needs the subgroup operations over 16-bit values, since a shader may use the two together.
    [[nodiscard]] bool has_16bit_support() const
    {
        return storage_buffer_16bit == VK_TRUE && uniform_and_storage_buffer_16bit == VK_TRUE
            && (!subgroups || subgroup_extended_types == VK_TRUE);
    }
    [[nodiscard]] bool has_f16() const { return shader_float16 == VK_TRUE && has_16bit_support(); }
    [[nodiscard]] bool has_int16() const { return shader_int16 == VK_TRUE && has_16bit_support(); }
    [[nodiscard]] bool has_int64_atomics() const { return shader_int64 == VK_TRUE && buffer_int64_atomics == VK_TRUE; }
    [[nodiscard]] bool has_shared_int64_atomics() const
    {
        return has_int64_atomics() && shared_int64_atomics == VK_TRUE;
    }
};

optional_shader_features query_optional_shader_features(VkPhysicalDevice dev)
{
    char const* const derivative_names[] = {VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME};
    auto const has_compute_derivatives = device_extensions_available(dev, derivative_names);
    auto derivatives = VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
    auto vk13 = VkPhysicalDeviceVulkan13Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
                                                 .pNext = has_compute_derivatives ? &derivatives : nullptr};
    auto vk12 = VkPhysicalDeviceVulkan12Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
                                                 .pNext = &vk13};
    auto vk11 = VkPhysicalDeviceVulkan11Features{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
                                                 .pNext = &vk12};
    auto features = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &vk11};
    vkGetPhysicalDeviceFeatures2(dev, &features);

    auto vk13_properties
        = VkPhysicalDeviceVulkan13Properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_PROPERTIES};
    auto subgroup = VkPhysicalDeviceSubgroupProperties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES,
                                                       .pNext = &vk13_properties};
    auto properties
        = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &subgroup};
    vkGetPhysicalDeviceProperties2(dev, &properties);

    // SGL's subgroup family is one feature, so the device must have every operation of it in every stage it allows.
    constexpr auto stages = VkShaderStageFlags(VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT);
    constexpr auto ray_stages = VkShaderStageFlags(VK_SHADER_STAGE_RAYGEN_BIT_KHR | VK_SHADER_STAGE_CLOSEST_HIT_BIT_KHR
                                                   | VK_SHADER_STAGE_MISS_BIT_KHR | VK_SHADER_STAGE_CALLABLE_BIT_KHR);
    constexpr auto operations = VkSubgroupFeatureFlags(
        VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_VOTE_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT
        | VK_SUBGROUP_FEATURE_BALLOT_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_BIT | VK_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT
        | VK_SUBGROUP_FEATURE_QUAD_BIT);

    auto const linear = has_compute_derivatives ? derivatives.computeDerivativeGroupLinear : VK_FALSE;
    return {
        .shader_float16 = vk12.shaderFloat16,
        .shader_int16 = features.features.shaderInt16,
        .shader_int64 = features.features.shaderInt64,
        .shader_float64 = features.features.shaderFloat64,
        .buffer_int64_atomics = vk12.shaderBufferInt64Atomics,
        .shared_int64_atomics = vk12.shaderSharedInt64Atomics,
        .variable_descriptor_count = vk12.descriptorBindingVariableDescriptorCount,
        .storage_buffer_16bit = vk11.storageBuffer16BitAccess,
        .uniform_and_storage_buffer_16bit = vk11.uniformAndStorageBuffer16BitAccess,
        .storage_push_constant_16bit = vk11.storagePushConstant16,
        .subgroup_extended_types = vk12.shaderSubgroupExtendedTypes,
        .subgroup_size_control = vk13.subgroupSizeControl,
        .shader_output_layer = vk12.shaderOutputLayer,
        .draw_indirect_count = vk12.drawIndirectCount,
        .shader_output_viewport_index = vk12.shaderOutputViewportIndex,
        .multiview = vk11.multiview,
        .has_compute_derivatives = has_compute_derivatives,
        .compute_derivative_group_linear = linear,
        .compute_derivative_group_quads = has_compute_derivatives ? derivatives.computeDerivativeGroupQuads : VK_FALSE,
        // a quad operation of a compute stage is the one DXC writes in a linear derivative group
        .subgroups = (subgroup.supportedStages & stages) == stages
                  && (subgroup.supportedOperations & operations) == operations && linear == VK_TRUE,
        .subgroups_in_ray_stages = (subgroup.supportedStages & ray_stages) == ray_stages,
        .sampled_image_array_non_uniform_indexing = vk12.shaderSampledImageArrayNonUniformIndexing,
        .storage_buffer_array_non_uniform_indexing = vk12.shaderStorageBufferArrayNonUniformIndexing,
        .storage_image_array_non_uniform_indexing = vk12.shaderStorageImageArrayNonUniformIndexing,
        .uniform_buffer_array_non_uniform_indexing = vk12.shaderUniformBufferArrayNonUniformIndexing,
        .vk13_properties = vk13_properties,
    };
}

// Creates a timeline semaphore starting at `initial_value`.
// Read with vkGetSemaphoreCounterValue and waited on with vkWaitSemaphores — no host event needed.
VkResult create_timeline_semaphore(VkDevice device, u64 initial_value, VkSemaphore& out)
{
    auto const type_info = VkSemaphoreTypeCreateInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
        .initialValue = initial_value,
    };
    auto const info = VkSemaphoreCreateInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &type_info,
    };
    return vkCreateSemaphore(device, &info, nullptr, &out);
}
} // namespace
} // namespace sg::backend::vulkan

namespace sg
{
cc::vector<adapter_info> enumerate_vulkan_adapters()
{
    using namespace sg::backend::vulkan;

    // Instance creation takes the same process-wide hold a context's does; see create_vulkan_context.
    sg::impl::device_lifecycle_hold const lifecycle;

    auto const app = VkApplicationInfo{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "shaped-graphics",
        .apiVersion = k_required_api_version,
    };
    auto const instance_info = VkInstanceCreateInfo{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
    };
    VkInstance instance = VK_NULL_HANDLE;
    auto out = cc::vector<adapter_info>();
    auto const created = [&]
    {
        sg::impl::device_driver_barrier const barrier; // see context/impl/forward_waits.hh
        return vkCreateInstance(&instance_info, nullptr, &instance);
    }();
    if (created != VK_SUCCESS)
        return out;
    for (auto device : physical_devices(instance))
    {
        u32 family = 0;
        if (find_graphics_queue_family(device, family))
            out.push_back(describe_adapter(device));
    }
    vkDestroyInstance(instance, nullptr);
    return out;
}

cc::result<context_handle> create_vulkan_context(backend::vulkan::vulkan_config const& config)
{
    using namespace sg::backend::vulkan;

    // Excludes every other device creation and teardown, and every ray-tracing driver call, in the process for the
    // duration; see shaped-graphics/context/impl/device_lifecycle.hh.
    // Held across instance AND device creation, since the deadlock is against either.
    sg::impl::device_lifecycle_hold const lifecycle;

    // Validation is best-effort: enabled only when both the layer and VK_EXT_debug_utils are present.
    bool const enable_validation
        = config.enable_validation_layers && validation_layer_available() && debug_utils_extension_available();

    // Synchronization validation rides the same layer but is requested separately, through an extension the layer
    // itself implements rather than the driver.
    bool const enable_sync_validation
        = enable_validation && config.enable_sync_validation
       && instance_extension_available(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME, k_validation_layer);

    auto const app = VkApplicationInfo{
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "shaped-graphics",
        .apiVersion = k_required_api_version, // the floor every feature below is core in; see k_required_api_version
    };

    // Debug utils is enabled wherever the loader has it, validation or not: it is what names objects and labels
    // command buffers for a capture tool, and it costs nothing a caller does not call.
    bool const enable_debug_utils = debug_utils_extension_available();

    cc::vector<char const*> layers;
    cc::vector<char const*> extensions;
    if (enable_validation)
        layers.push_back(k_validation_layer);
    if (enable_debug_utils)
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (enable_sync_validation)
        extensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);

    // Presentation extensions, each enabled only where the loader has it.
    // An instance extension that is not there fails instance creation outright, and a context that cannot present is
    // still a usable context.
    // Which of them a swapchain then needs is decided per swapchain: headless takes the headless surface, a window
    // takes its platform's.
    bool const has_surface = instance_extension_available(VK_KHR_SURFACE_EXTENSION_NAME);
    bool const has_headless_surface = has_surface && instance_extension_available(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    if (has_surface)
        extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
    if (has_headless_surface)
        extensions.push_back(VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME);
    // One optional extension per windowing system this build can compile a surface call for.
    // Enabled only where the loader has it, since an instance extension that is not there fails creation outright.
    bool platform_surface[sg::window_platform_count] = {};
    auto const enable_platform_surface = [&](sg::window_platform platform, char const* name)
    {
        if (!has_surface || !instance_extension_available(name))
            return;
        platform_surface[int(platform)] = true;
        extensions.push_back(name);
    };
#ifdef VK_USE_PLATFORM_WIN32_KHR
    enable_platform_surface(sg::window_platform::win32, VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
    enable_platform_surface(sg::window_platform::xlib, VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
    enable_platform_surface(sg::window_platform::xcb, VK_KHR_XCB_SURFACE_EXTENSION_NAME);
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
    enable_platform_surface(sg::window_platform::wayland, VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME);
#endif

    // Copies, since a name is handed to Vulkan as a terminated string and the config is const; they must outlive device creation.
    auto extra_instance_extensions = config.extra_instance_extensions;
    auto extra_device_extensions = config.extra_device_extensions;
    if (auto const added = append_extra_extensions(extensions, extra_instance_extensions,
                                                   [](char const* name) { return instance_extension_available(name); });
        !added.empty())
        return cc::error(cc::format("the Vulkan loader does not offer the requested instance extension {}", added));

    auto const dbg_info = make_debug_messenger_info();

    // Chained ahead of the messenger rather than instead of it, so sync-validation findings arrive through the same
    // callback as every other message and fail a test the same way.
    VkValidationFeatureEnableEXT const sync_features[] = {VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT};
    auto const validation_features = VkValidationFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
        .pNext = &dbg_info,
        .enabledValidationFeatureCount = 1,
        .pEnabledValidationFeatures = sync_features,
    };

    void const* instance_pnext = nullptr;
    if (enable_sync_validation)
        instance_pnext = &validation_features;
    else if (enable_validation)
        instance_pnext = &dbg_info;

    auto const instance_info = VkInstanceCreateInfo{
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pNext = instance_pnext, // catches messages during instance create/destroy too
        .pApplicationInfo = &app,
        .enabledLayerCount = u32(layers.size()),
        .ppEnabledLayerNames = layers.data(),
        .enabledExtensionCount = u32(extensions.size()),
        .ppEnabledExtensionNames = extensions.data(),
    };

    VkInstance instance = VK_NULL_HANDLE;
    auto const instance_created = [&]
    {
        sg::impl::device_driver_barrier const barrier; // see context/impl/forward_waits.hh
        return config.create_instance ? config.create_instance(instance_info, instance)
                                      : vkCreateInstance(&instance_info, nullptr, &instance);
    }();
    if (instance_created != VK_SUCCESS)
        return vulkan_error(instance_created, config.create_instance ? "vulkan_config::create_instance failed"
                                                                     : "vkCreateInstance failed");
    if (instance == VK_NULL_HANDLE)
        return cc::error("vulkan_config::create_instance reported success and created no instance");

    // The standalone messenger is created after the context below, so it can carry it as user data and a caller can
    // redirect messages with set_message_callback.
    // Instance create/destroy messages are already covered by dbg_info on the instance's pNext.
    VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;

    // Physical device selection: rank every device that exposes a graphics queue, keep the best — or take the one the caller chose.
    // An explicit choice, a callback or a LUID, wins over SC_GPU, which only steers sg's own ranking.
    auto const explicit_choice = config.choose_physical_device || config.adapter_luid.has_value();
    auto const selector = explicit_choice ? cc::string() : sg::gpu_selector_from_environment();
    auto picked = cc::optional<selected_physical_device>();
    auto refusal = cc::string();
    if (config.choose_physical_device)
        picked = chosen_physical_device(config.choose_physical_device(instance));
    else if (config.adapter_luid.has_value())
        picked = chosen_physical_device(physical_device_with_luid(instance, config.adapter_luid.value()));
    else
        picked = pick_physical_device(instance, config.prefer_software_device, selector, refusal);
    if (!picked.has_value())
    {
        auto message
            = config.choose_physical_device
                ? cc::string("vulkan_config::choose_physical_device chose no device, or one without a graphics "
                             "queue")
            : config.adapter_luid.has_value()
                ? cc::format("no Vulkan device with a graphics queue has the LUID {:x}", config.adapter_luid.value())
            : !refusal.empty()
                ? (selector.empty()
                       ? cc::format("no Vulkan device sg can run on: {}", refusal)
                       : cc::format("SC_GPU='{}' matches no Vulkan device sg can run on: {}", selector, refusal))
            : selector.empty()
                ? cc::string("no Vulkan device with a graphics queue found")
                : cc::format("SC_GPU='{}' matches no Vulkan device with a graphics queue; the devices are: {}",
                             selector, physical_device_names(instance));
        destroy_debug_messenger(instance, messenger);
        vkDestroyInstance(instance, nullptr);
        return cc::error(cc::move(message));
    }
    auto const best_device = picked.value().device;
    auto const best_family = picked.value().queue_family;

    // Everything created from here is owned by this function until the context takes it, so one guard unwinds
    // whatever exists at the point of an early return.
    // It disarms once the context owns the handles, which is why the success path frees nothing.
    VkDevice device = VK_NULL_HANDLE;
    VkSemaphore epoch_timeline = VK_NULL_HANDLE;
    VkSemaphore submission_timeline = VK_NULL_HANDLE;
    bool owned_by_context = false;
    CC_DEFER
    {
        if (owned_by_context)
            return;
        if (submission_timeline != VK_NULL_HANDLE)
            vkDestroySemaphore(device, submission_timeline, nullptr);
        if (epoch_timeline != VK_NULL_HANDLE)
            vkDestroySemaphore(device, epoch_timeline, nullptr);
        if (device != VK_NULL_HANDLE)
        {
            sg::impl::device_driver_barrier const barrier;
            vkDestroyDevice(device, nullptr);
        }
        destroy_debug_messenger(instance, messenger);
        vkDestroyInstance(instance, nullptr);
    };

    // Refuse a device under the floor, naming what it is missing; only a device chosen by the caller can be one.
    if (auto const missing = missing_floor_capability(best_device); !missing.empty())
        return cc::error(cc::format("selected Vulkan device does not support {}", missing));

    // Ray tracing is optional above the floor: enable the extensions where the device has them, and record the
    // answer so cmd.raytracing.is_supported() reports the device rather than a hardcoded false.
    bool raytracing_supported = device_extensions_available(best_device, k_raytracing_extensions);

    cc::vector<char const*> device_extensions;
    device_extensions.push_back(k_descriptor_buffer_extension);
    device_extensions.push_back(k_robustness2_extension);

    // The device half of presentation.
    // Optional: a device without it simply cannot create a swapchain.
    char const* const swapchain_names[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    bool const swapchain_supported = has_surface && device_extensions_available(best_device, swapchain_names);
    if (swapchain_supported)
        device_extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (raytracing_supported)
        for (auto const* name : k_raytracing_extensions)
            device_extensions.push_back(name);

    // Opacity micromaps are optional above ray tracing, and enabled wherever the device grants them.
    char const* const micromap_names[] = {VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME};
    auto micromap_supported = false;
    if (raytracing_supported && device_extensions_available(best_device, micromap_names))
    {
        auto micromap_query = VkPhysicalDeviceOpacityMicromapFeaturesEXT{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT,
        };
        auto features
            = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &micromap_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        micromap_supported = micromap_query.micromap == VK_TRUE;
    }
    if (micromap_supported)
        device_extensions.push_back(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);

    // A partitioned tlas, updated in place: optional above ray tracing too, and enabled wherever the device grants it.
    char const* const partitioned_names[] = {VK_NV_PARTITIONED_ACCELERATION_STRUCTURE_EXTENSION_NAME};
    auto partitioned_supported = false;
    if (raytracing_supported && device_extensions_available(best_device, partitioned_names))
    {
        auto partitioned_query = VkPhysicalDevicePartitionedAccelerationStructureFeaturesNV{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PARTITIONED_ACCELERATION_STRUCTURE_FEATURES_NV,
        };
        auto features = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                                  .pNext = &partitioned_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        partitioned_supported = partitioned_query.partitionedAccelerationStructure == VK_TRUE;
    }
    if (partitioned_supported)
        device_extensions.push_back(VK_NV_PARTITIONED_ACCELERATION_STRUCTURE_EXTENSION_NAME);

    // Clustered geometry: optional above ray tracing too, and enabled wherever the device grants it.
    char const* const cluster_names[] = {VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME};
    auto clusters_supported = false;
    if (raytracing_supported && device_extensions_available(best_device, cluster_names))
    {
        auto cluster_query = VkPhysicalDeviceClusterAccelerationStructureFeaturesNV{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV,
        };
        auto features
            = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &cluster_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        clusters_supported = cluster_query.clusterAccelerationStructure == VK_TRUE;
    }
    if (clusters_supported)
        device_extensions.push_back(VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME);

    // A native float add, which SGL's `atomic[float].add` uses where it is granted in a buffer and in workgroup memory
    // alike, and writes as a compare-exchange loop otherwise.
    char const* const float_atomic_names[] = {VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME};
    auto float_atomic_add_supported = false;
    if (device_extensions_available(best_device, float_atomic_names))
    {
        auto float_atomic_query = VkPhysicalDeviceShaderAtomicFloatFeaturesEXT{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,
        };
        auto features = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                                  .pNext = &float_atomic_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        // SGL's native float atomics load, store and exchange the same floats they add to, in both storage classes
        float_atomic_add_supported = float_atomic_query.shaderBufferFloat32AtomicAdd == VK_TRUE
                                  && float_atomic_query.shaderSharedFloat32AtomicAdd == VK_TRUE
                                  && float_atomic_query.shaderBufferFloat32Atomics == VK_TRUE
                                  && float_atomic_query.shaderSharedFloat32Atomics == VK_TRUE;
    }
    if (float_atomic_add_supported)
        device_extensions.push_back(VK_EXT_SHADER_ATOMIC_FLOAT_EXTENSION_NAME);

    // SGL's quad votes, whose derivatives are their quads' (QuadDerivativesKHR), as DXC writes HLSL's QuadAny
    auto quad_control_supported = false;
#if defined(VK_KHR_shader_quad_control) && defined(VK_KHR_shader_maximal_reconvergence)
    char const* const quad_control_names[]
        = {VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME, VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME};
    if (device_extensions_available(best_device, quad_control_names))
    {
        auto reconvergence_query = VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR,
        };
        auto quad_query = VkPhysicalDeviceShaderQuadControlFeaturesKHR{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR,
            .pNext = &reconvergence_query,
        };
        auto features
            = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &quad_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        quad_control_supported
            = quad_query.shaderQuadControl == VK_TRUE && reconvergence_query.shaderMaximalReconvergence == VK_TRUE;
    }
    if (quad_control_supported)
    {
        device_extensions.push_back(VK_KHR_SHADER_QUAD_CONTROL_EXTENSION_NAME);
        device_extensions.push_back(VK_KHR_SHADER_MAXIMAL_RECONVERGENCE_EXTENSION_NAME);
    }
#endif

    // The mesh and task stages, which sg's feature grants together.
    char const* const mesh_names[] = {VK_EXT_MESH_SHADER_EXTENSION_NAME};
    auto mesh_shader_supported = false;
    if (device_extensions_available(best_device, mesh_names))
    {
        auto mesh_query = VkPhysicalDeviceMeshShaderFeaturesEXT{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
        };
        auto features
            = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &mesh_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        mesh_shader_supported = mesh_query.meshShader == VK_TRUE && mesh_query.taskShader == VK_TRUE;
    }
    if (mesh_shader_supported)
        device_extensions.push_back(VK_EXT_MESH_SHADER_EXTENSION_NAME);

    // What the driver reports of each pipeline it compiles, only where the config asks, since capturing costs.
    char const* const statistics_names[] = {VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME};
    auto statistics_supported = false;
    if ((config.capture_driver_statistics || config.capture_driver_representations)
        && device_extensions_available(best_device, statistics_names))
    {
        auto statistics_query = VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
        };
        auto features = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
                                                  .pNext = &statistics_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        statistics_supported = statistics_query.pipelineExecutableInfo == VK_TRUE;
    }
    if (statistics_supported)
        device_extensions.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);

    // Shader execution reordering, which SGL writes as SPIR-V instructions of its own, since DXC lowers none of HLSL's.
    // Only a reordering device counts: one whose hint is `none` regroups nothing, and SGL's hit objects are no use there.
    auto reorder_supported = false;
#ifdef VK_EXT_ray_tracing_invocation_reorder
    char const* const reorder_names[] = {VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME};
    if (raytracing_supported && device_extensions_available(best_device, reorder_names))
    {
        auto reorder_query = VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_EXT,
        };
        auto features
            = VkPhysicalDeviceFeatures2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &reorder_query};
        vkGetPhysicalDeviceFeatures2(best_device, &features);
        auto reorder_props = VkPhysicalDeviceRayTracingInvocationReorderPropertiesEXT{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_PROPERTIES_EXT,
        };
        auto props = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                                 .pNext = &reorder_props};
        vkGetPhysicalDeviceProperties2(best_device, &props);
        reorder_supported = reorder_query.rayTracingInvocationReorder == VK_TRUE
                         && reorder_props.rayTracingInvocationReorderReorderingHint
                                == VK_RAY_TRACING_INVOCATION_REORDER_MODE_REORDER_EXT;
    }
    if (reorder_supported)
        device_extensions.push_back(VK_EXT_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME);
#endif

    auto const shader_features = query_optional_shader_features(best_device);
    if (shader_features.has_compute_derivatives)
        device_extensions.push_back(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);

    // A point is one pixel in sg, as WebGPU has it, and SGL's vertex stages write no point size.
    // Vulkan draws a point list only from a stage that writes one, unless maintenance5 makes an unwritten size 1.0.
    // Optional, since it is above the 1.3 floor: without it a point list drawn with such a shader fails validation.
    char const* const maintenance5_names[] = {VK_KHR_MAINTENANCE_5_EXTENSION_NAME};
    bool const maintenance5_supported = device_extensions_available(best_device, maintenance5_names);
    if (maintenance5_supported)
        device_extensions.push_back(VK_KHR_MAINTENANCE_5_EXTENSION_NAME);

    if (auto const added = append_extra_extensions(device_extensions, extra_device_extensions,
                                                   [&](char const* name)
                                                   {
                                                       char const* const names[] = {name};
                                                       return device_extensions_available(best_device, names);
                                                   });
        !added.empty())
        return cc::error(cc::format("the chosen Vulkan device does not offer the requested device extension {}", added));

    // Logical device with a single graphics queue.
    // Every feature is enabled up front, whether or not the milestone using it has landed: a feature costs nothing
    // unused, and enabling them one at a time means re-editing this chain for each.
    // The transfer family and how many of its queues async transfer gets: two where it can, one otherwise.
    u32 transfer_family_queue_count = 0;
    u32 const transfer_family = find_transfer_queue_family(best_device, best_family, transfer_family_queue_count);
    bool const transfer_shares_graphics_family = transfer_family == best_family;
    u32 transfer_queue_count = transfer_family_queue_count >= 2 ? 2u : 1u;
    if (transfer_shares_graphics_family)
    {
        // The graphics family already spends one queue on rendering, so only what is left over is available.
        transfer_queue_count = transfer_family_queue_count >= 3 ? 2u : (transfer_family_queue_count >= 2 ? 1u : 0u);
    }

    float const queue_priority = 1.0f;
    auto const queue_info = VkDeviceQueueCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = best_family,
        .queueCount = 1,
        .pQueuePriorities = &queue_priority,
    };

    auto ray_query_features = VkPhysicalDeviceRayQueryFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
        .rayQuery = VK_TRUE,
    };
    auto accel_features = VkPhysicalDeviceAccelerationStructureFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        .pNext = &ray_query_features,
        .accelerationStructure = VK_TRUE,
    };
    auto rt_pipeline_features = VkPhysicalDeviceRayTracingPipelineFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR,
        .pNext = &accel_features,
        .rayTracingPipeline = VK_TRUE,
    };
    auto robustness2_features = VkPhysicalDeviceRobustness2FeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
        .pNext = raytracing_supported ? static_cast<void*>(&rt_pipeline_features) : nullptr,
        // Only nullDescriptor: robustBufferAccess2 and robustImageAccess2 define what an out-of-bounds access
        // returns, which sg does not promise and which costs performance to guarantee.
        .nullDescriptor = VK_TRUE,
    };
    auto derivative_features = VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR,
        .pNext = &robustness2_features,
        .computeDerivativeGroupQuads = shader_features.compute_derivative_group_quads,
        .computeDerivativeGroupLinear = shader_features.compute_derivative_group_linear,
    };
    auto descriptor_buffer_features = VkPhysicalDeviceDescriptorBufferFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_FEATURES_EXT,
        .pNext = shader_features.has_compute_derivatives ? static_cast<void*>(&derivative_features)
                                                         : static_cast<void*>(&robustness2_features),
        .descriptorBuffer = VK_TRUE,
    };
    auto vk13_features = VkPhysicalDeviceVulkan13Features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &descriptor_buffer_features,
        // DXC writes HLSL's `discard` as a demotion to a helper, which keeps the pixel in its quad's derivatives.
        // SGL states that on every target, and the capability is invalid unless the feature, which 1.3 requires, is enabled.
        .shaderDemoteToHelperInvocation = VK_TRUE,
        // A pipeline asks for a subgroup size through it, where the device can set one.
        .subgroupSizeControl = shader_features.subgroup_size_control,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE,
    };
    auto vk12_features = VkPhysicalDeviceVulkan12Features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &vk13_features,
        .shaderBufferInt64Atomics = shader_features.buffer_int64_atomics,
        .shaderSharedInt64Atomics = shader_features.shared_int64_atomics,
        .shaderFloat16 = shader_features.shader_float16,
        .shaderUniformBufferArrayNonUniformIndexing = shader_features.uniform_buffer_array_non_uniform_indexing,
        .shaderSampledImageArrayNonUniformIndexing = shader_features.sampled_image_array_non_uniform_indexing,
        .shaderStorageBufferArrayNonUniformIndexing = shader_features.storage_buffer_array_non_uniform_indexing,
        .shaderStorageImageArrayNonUniformIndexing = shader_features.storage_image_array_non_uniform_indexing,
        .descriptorBindingUpdateUnusedWhilePending = VK_TRUE,
        .descriptorBindingPartiallyBound = VK_TRUE,
        .descriptorBindingVariableDescriptorCount = shader_features.variable_descriptor_count,
        .runtimeDescriptorArray = VK_TRUE,
        .scalarBlockLayout = VK_TRUE,
        .shaderSubgroupExtendedTypes = shader_features.subgroup_extended_types,
        .drawIndirectCount = shader_features.draw_indirect_count,
        // How the query system resets a pool: vkCmdResetQueryPool cannot be recorded inside a render-pass instance,
        // and a timestamp legitimately can be.
        // See vulkan_query.hh.
        .hostQueryReset = VK_TRUE,
        .timelineSemaphore = VK_TRUE,
        .bufferDeviceAddress = VK_TRUE,
        .shaderOutputViewportIndex = shader_features.shader_output_viewport_index,
        .shaderOutputLayer = shader_features.shader_output_layer,
    };
    // One create-info per family: the graphics one always, plus the transfer family when it is a different one.
    // A shared family asks for its extra queues on the single info instead, which Vulkan requires — two infos for one
    // family is invalid.
    // Three entries covers every case: the shared family asks for at most 1 graphics + 2 transfer queues.
    float const transfer_priorities[3] = {1.0f, 1.0f, 1.0f};
    cc::vector<VkDeviceQueueCreateInfo> queue_infos;
    if (transfer_shares_graphics_family)
    {
        auto shared = queue_info;
        shared.queueCount = 1 + transfer_queue_count;
        shared.pQueuePriorities = transfer_priorities;
        queue_infos.push_back(transfer_queue_count != 0 ? shared : queue_info);
    }
    else
    {
        queue_infos.push_back(queue_info);
        if (transfer_queue_count != 0)
            queue_infos.push_back(VkDeviceQueueCreateInfo{
                .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                .queueFamilyIndex = transfer_family,
                .queueCount = transfer_queue_count,
                .pQueuePriorities = transfer_priorities,
            });
    }

    // `shaderDrawParameters` is what SPIR-V's DrawParameters capability needs enabled, and every HLSL vertex shader
    // reading SV_VertexID declares it — see missing_required_capability.
    auto vk11_features = VkPhysicalDeviceVulkan11Features{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES,
        .pNext = &vk12_features,
        .storageBuffer16BitAccess = shader_features.storage_buffer_16bit,
        .uniformAndStorageBuffer16BitAccess = shader_features.uniform_and_storage_buffer_16bit,
        .storagePushConstant16 = shader_features.storage_push_constant_16bit,
        .multiview = shader_features.multiview,
        .shaderDrawParameters = VK_TRUE,
    };

    // **The core 1.0 features go through `pNext`, not `pEnabledFeatures`**: the two are mutually exclusive, and the
    // chain already carries the 1.1, 1.2 and 1.3 structures.
    // `fragmentStoresAndAtomics` is the one sg needs — without it a fragment shader may not write a storage buffer,
    // which is a binding group sg's raster scope accepts.
    // `imageCubeArray` is what a cube-array view needs, which WebGPU core binds and every desktop device has.
    // `shaderStorageImageExtendedFormats` is enabled wherever the device has it.
    // sg::feature::extended_image_formats reports it together with the per-format storage support of bgra8_unorm and
    // of the 16-bit normalized formats.
    // So are the geometry and tessellation stages, per-sample shading and wireframe fill, which sg::feature reports the same way:
    // a pipeline that uses one without the device feature enabled fails validation, whatever the device has.
    // `samplerAnisotropy` is enabled wherever the device has it too, and a sampler asking for anisotropy without it is created with it off.
    // `drawIndirectFirstInstance` too, without which an indirect record's `first_instance` must be 0.
    // `multiDrawIndirect` too, without which an indirect draw call takes one record and a GPU-written count at most 1.
    // `shaderClipDistance` too, which sg::feature::clip_distances reports.
    // `independentBlend` too, without which every color target of a pipeline must blend alike, as dx12, metal and webgpu never ask.
    auto supported = VkPhysicalDeviceFeatures{};
    vkGetPhysicalDeviceFeatures(best_device, &supported);
    auto core_features = VkPhysicalDeviceFeatures2{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &vk11_features,
        .features = {.imageCubeArray = supported.imageCubeArray,
                     .independentBlend = supported.independentBlend,
                     .geometryShader = supported.geometryShader,
                     .multiViewport = supported.multiViewport,
                     .multiDrawIndirect = supported.multiDrawIndirect,
                     .tessellationShader = supported.tessellationShader,
                     .sampleRateShading = supported.sampleRateShading,
                     .drawIndirectFirstInstance = supported.drawIndirectFirstInstance,
                     .fillModeNonSolid = supported.fillModeNonSolid,
                     .samplerAnisotropy = supported.samplerAnisotropy,
                     .textureCompressionBC = supported.textureCompressionBC,
                     .vertexPipelineStoresAndAtomics = supported.vertexPipelineStoresAndAtomics,
                     .fragmentStoresAndAtomics = VK_TRUE,
                     .shaderStorageImageExtendedFormats = supported.shaderStorageImageExtendedFormats,
                     .shaderClipDistance = supported.shaderClipDistance,
                     .shaderFloat64 = shader_features.shader_float64,
                     .shaderInt64 = shader_features.shader_int64,
                     .shaderInt16 = shader_features.shader_int16},
    };

    auto maintenance5_features = VkPhysicalDeviceMaintenance5FeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES_KHR,
        .pNext = &core_features,
        .maintenance5 = VK_TRUE,
    };

    auto micromap_features = VkPhysicalDeviceOpacityMicromapFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT,
        .pNext = maintenance5_supported ? static_cast<void*>(&maintenance5_features) : static_cast<void*>(&core_features),
        .micromap = VK_TRUE,
    };

    void* const after_quad_control
        = micromap_supported ? static_cast<void*>(&micromap_features) : micromap_features.pNext;
#if defined(VK_KHR_shader_quad_control) && defined(VK_KHR_shader_maximal_reconvergence)
    auto quad_control_features = VkPhysicalDeviceShaderQuadControlFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_QUAD_CONTROL_FEATURES_KHR,
        .pNext = after_quad_control,
        .shaderQuadControl = VK_TRUE,
    };
    auto reconvergence_features = VkPhysicalDeviceShaderMaximalReconvergenceFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MAXIMAL_RECONVERGENCE_FEATURES_KHR,
        .pNext = &quad_control_features,
        .shaderMaximalReconvergence = VK_TRUE,
    };
    void* const after_float_atomic
        = quad_control_supported ? static_cast<void*>(&reconvergence_features) : after_quad_control;
#else
    void* const after_float_atomic = after_quad_control;
#endif
    auto float_atomic_features = VkPhysicalDeviceShaderAtomicFloatFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_FLOAT_FEATURES_EXT,
        .pNext = after_float_atomic,
        .shaderBufferFloat32Atomics = VK_TRUE,
        .shaderBufferFloat32AtomicAdd = VK_TRUE,
        .shaderSharedFloat32Atomics = VK_TRUE,
        .shaderSharedFloat32AtomicAdd = VK_TRUE,
    };

    auto* const after_mesh
        = float_atomic_add_supported ? static_cast<void*>(&float_atomic_features) : float_atomic_features.pNext;
    auto mesh_features = VkPhysicalDeviceMeshShaderFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT,
        .pNext = after_mesh,
        .taskShader = VK_TRUE,
        .meshShader = VK_TRUE,
    };

    void* const after_reorder = mesh_shader_supported ? static_cast<void*>(&mesh_features) : after_mesh;
#ifdef VK_EXT_ray_tracing_invocation_reorder
    auto reorder_features = VkPhysicalDeviceRayTracingInvocationReorderFeaturesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_EXT,
        .pNext = after_reorder,
        .rayTracingInvocationReorder = VK_TRUE,
    };
    void const* const chain = reorder_supported ? static_cast<void const*>(&reorder_features) : after_reorder;
#else
    void const* const chain = after_reorder;
#endif

    auto statistics_features = VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR,
        .pNext = const_cast<void*>(chain),
        .pipelineExecutableInfo = VK_TRUE,
    };
    void const* const with_statistics = statistics_supported ? static_cast<void const*>(&statistics_features) : chain;

    auto partitioned_features = VkPhysicalDevicePartitionedAccelerationStructureFeaturesNV{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PARTITIONED_ACCELERATION_STRUCTURE_FEATURES_NV,
        .pNext = const_cast<void*>(with_statistics),
        .partitionedAccelerationStructure = VK_TRUE,
    };
    void const* const with_partitioned
        = partitioned_supported ? static_cast<void const*>(&partitioned_features) : with_statistics;

    auto cluster_features = VkPhysicalDeviceClusterAccelerationStructureFeaturesNV{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV,
        .pNext = const_cast<void*>(with_partitioned),
        .clusterAccelerationStructure = VK_TRUE,
    };
    void const* const with_clusters = clusters_supported ? static_cast<void const*>(&cluster_features) : with_partitioned;

    auto const device_info = VkDeviceCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = with_clusters,
        .queueCreateInfoCount = u32(queue_infos.size()),
        .pQueueCreateInfos = queue_infos.data(),
        .enabledExtensionCount = u32(device_extensions.size()),
        .ppEnabledExtensionNames = device_extensions.data(),
    };

    auto const created = [&]
    {
        sg::impl::device_driver_barrier const barrier; // see context/impl/forward_waits.hh
        if (config.create_device)
            return config.create_device(best_device, device_info, device);
        return vkCreateDevice(best_device, &device_info, nullptr, &device);
    }();
    if (created != VK_SUCCESS)
        return vulkan_error(created,
                            config.create_device ? "vulkan_config::create_device failed" : "vkCreateDevice failed");
    if (device == VK_NULL_HANDLE)
        return cc::error("vulkan_config::create_device reported success and created no device");

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, best_family, 0, &queue);

    // The transfer queues, if any.
    // A shared family hands them out after the graphics queue's own index.
    u32 const transfer_base_index = transfer_shares_graphics_family ? 1u : 0u;
    VkQueue transfer_queues[2] = {VK_NULL_HANDLE, VK_NULL_HANDLE};
    for (u32 i = 0; i < transfer_queue_count; ++i)
        vkGetDeviceQueue(device, transfer_family, transfer_base_index + i, &transfer_queues[i]);

    // Two timeline semaphores on the one queue: the epoch timeline drives reclamation, the submission timeline answers per-list completion.
    // Each starts at first-1, so nothing reads as complete before the first signal.
    if (VkResult r = create_timeline_semaphore(device, u64(sg::epoch::first) - 1, epoch_timeline); r != VK_SUCCESS)
        return vulkan_error(r, "vkCreateSemaphore (epoch timeline) failed");

    if (VkResult r = create_timeline_semaphore(device, u64(sg::submission_token::first) - 1, submission_timeline);
        r != VK_SUCCESS)
        return vulkan_error(r, "vkCreateSemaphore (submission timeline) failed");

    auto ctx = std::make_shared<vulkan_context>(instance, best_device, device, queue, best_family, epoch_timeline,
                                                submission_timeline, messenger);

    // Starts at 0 and only the host raises it, so the completion signal waiter's first wake is generation 1.
    if (VkResult r = create_timeline_semaphore(device, 0, ctx->_completion_wake_timeline); r != VK_SUCCESS)
        return vulkan_error(r, "vkCreateSemaphore (completion wake timeline) failed");

    // The context owns every handle above from here on, and its destructor releases them.
    // Disarming the guard now rather than at the end of the function is what keeps a later failure from freeing
    // them twice — once through ~vulkan_context and once through the guard.
    owned_by_context = true;

    // Descriptor sizes and the offset alignment are device properties, so the bind path reads them once here rather
    // than querying per allocation.
    auto descriptor_props = VkPhysicalDeviceDescriptorBufferPropertiesEXT{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT,
    };
    // The ray-tracing limits ride the same query, chained only where the extensions are there: asking for them on a
    // device without the extensions is undefined rather than merely empty.
    auto accel_props = VkPhysicalDeviceAccelerationStructurePropertiesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR,
        .pNext = &descriptor_props,
    };
    auto rt_pipeline_props = VkPhysicalDeviceRayTracingPipelinePropertiesKHR{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR,
        .pNext = &accel_props,
    };
    auto device_props = VkPhysicalDeviceProperties2{
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = raytracing_supported ? static_cast<void*>(&rt_pipeline_props) : static_cast<void*>(&descriptor_props),
    };
    vkGetPhysicalDeviceProperties2(best_device, &device_props);
    ctx->set_descriptor_buffer_properties(descriptor_props);
    ctx->set_device_properties(device_props.properties);

    ctx->set_adapter_info(describe_adapter(best_device));
    log_adapter(ctx->metrics.adapter());

    // Ray tracing is supported only if its entry points are actually there too, which is the same all-or-nothing rule
    // the descriptor-buffer loader applies — except that here a false answer is a legitimate device rather than a
    // reason to refuse one.
    if (raytracing_supported)
    {
        ctx->set_raytracing_properties(accel_props, rt_pipeline_props);
        raytracing_supported = ctx->_raytracing_functions.load(device);
    }
    ctx->set_raytracing_supported(raytracing_supported);
    ctx->set_correct_anisotropic_lod(config.correct_anisotropic_lod);
    if (raytracing_supported && micromap_supported && ctx->_raytracing_functions.load_micromaps(device))
    {
        auto micromap_props = VkPhysicalDeviceOpacityMicromapPropertiesEXT{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_PROPERTIES_EXT,
        };
        auto props = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                                 .pNext = &micromap_props};
        vkGetPhysicalDeviceProperties2(best_device, &props);
        ctx->_opacity_micromap = micromap_props;
    }
    if (raytracing_supported && partitioned_supported && ctx->_raytracing_functions.load_partitioned(device))
        ctx->_partitioned_tlas = true;
    if (raytracing_supported && clusters_supported && ctx->_raytracing_functions.load_clusters(device))
    {
        auto cluster_props = VkPhysicalDeviceClusterAccelerationStructurePropertiesNV{
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_PROPERTIES_NV,
        };
        auto props = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                                 .pNext = &cluster_props};
        vkGetPhysicalDeviceProperties2(best_device, &props);
        ctx->_clusters = cluster_props;
    }
    ctx->_shader_f16 = shader_features.has_f16();
    ctx->_shader_int16 = shader_features.has_int16();
    ctx->_shader_int64 = shader_features.shader_int64 == VK_TRUE;
    ctx->_shader_f64 = shader_features.shader_float64 == VK_TRUE;
    ctx->_shader_int64_atomics = shader_features.has_int64_atomics();
    ctx->_shader_shared_int64_atomics = shader_features.has_shared_int64_atomics();
    ctx->_unbounded_binding_arrays = shader_features.variable_descriptor_count == VK_TRUE;
    // a device that runs ray-tracing pipelines has the operations in their stages, or SGL has no subgroups on it
    ctx->_subgroups = shader_features.subgroups && (!raytracing_supported || shader_features.subgroups_in_ray_stages);
    ctx->_vertex_layer_output = shader_features.shader_output_layer == VK_TRUE;
    ctx->_indirect_draw_count = shader_features.draw_indirect_count == VK_TRUE && supported.multiDrawIndirect == VK_TRUE;
    ctx->_multi_viewport = supported.multiViewport == VK_TRUE && shader_features.shader_output_viewport_index == VK_TRUE;
    ctx->_view_instancing = shader_features.multiview == VK_TRUE;
    ctx->_vertex_pipeline_stores = supported.vertexPipelineStoresAndAtomics == VK_TRUE;
    ctx->_clip_distances = supported.shaderClipDistance == VK_TRUE;
    ctx->_float_atomic_add = float_atomic_add_supported;
    ctx->_quad_control = quad_control_supported;
    ctx->_shader_execution_reordering = raytracing_supported && reorder_supported;
    if (statistics_supported)
    {
        ctx->_get_pipeline_executable_properties = PFN_vkGetPipelineExecutablePropertiesKHR(
            vkGetDeviceProcAddr(device, "vkGetPipelineExecutablePropertiesKHR"));
        ctx->_get_pipeline_executable_statistics = PFN_vkGetPipelineExecutableStatisticsKHR(
            vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
        if (config.capture_driver_representations)
            ctx->_get_pipeline_executable_representations = PFN_vkGetPipelineExecutableInternalRepresentationsKHR(
                vkGetDeviceProcAddr(device, "vkGetPipelineExecutableInternalRepresentationsKHR"));
        if (ctx->_get_pipeline_executable_properties == nullptr)
        {
            ctx->_get_pipeline_executable_statistics = nullptr;
            ctx->_get_pipeline_executable_representations = nullptr;
        }
    }
    if (mesh_shader_supported)
        ctx->_cmd_draw_mesh_tasks = PFN_vkCmdDrawMeshTasksEXT(vkGetDeviceProcAddr(device, "vkCmdDrawMeshTasksEXT"));
    if (enable_debug_utils)
        ctx->_debug_utils = {
            .set_object_name = PFN_vkSetDebugUtilsObjectNameEXT(vkGetInstanceProcAddr(instance, "vkSetDebugUtilsObjectN"
                                                                                                "ameEXT")),
            .begin_label = PFN_vkCmdBeginDebugUtilsLabelEXT(vkGetInstanceProcAddr(instance, "vkCmdBeginDebugUtilsLabelE"
                                                                                            "XT")),
            .end_label = PFN_vkCmdEndDebugUtilsLabelEXT(vkGetInstanceProcAddr(instance, "vkCmdEndDebugUtilsLabelEXT")),
            .insert_label = PFN_vkCmdInsertDebugUtilsLabelEXT(vkGetInstanceProcAddr(instance, "vkCmdInsertDebugUtilsLab"
                                                                                              "elEXT")),
        };
    ctx->_cmd_draw_mesh_tasks_indirect
        = PFN_vkCmdDrawMeshTasksIndirectEXT(vkGetDeviceProcAddr(device, "vkCmdDrawMeshTasksIndirectEXT"));
    ctx->_mesh_shader = ctx->_cmd_draw_mesh_tasks != nullptr;
    if (shader_features.subgroup_size_control == VK_TRUE)
        ctx->_subgroup_size_control = {
            .min_size = shader_features.vk13_properties.minSubgroupSize,
            .max_size = shader_features.vk13_properties.maxSubgroupSize,
            .max_workgroup_subgroups = shader_features.vk13_properties.maxComputeWorkgroupSubgroups,
            .stages = shader_features.vk13_properties.requiredSubgroupSizeStages,
        };
    ctx->_group_pool.initialize(*ctx);
    // Required at the floor, so device creation would have failed without it.
    ctx->set_host_query_reset(true);
    ctx->_query_system.initialize(*ctx);
    ctx->set_presentation_support(swapchain_supported, has_headless_surface);
    for (int i = 0; i < sg::window_platform_count; ++i)
        ctx->set_window_platform_supported(sg::window_platform(i), platform_surface[i]);

    // Both directions get their own queue where the family could give two, and share one otherwise.
    // A device with no spare queue at all falls back to the graphics queue, which keeps async transfer correct while
    // making it asynchronous only in the CPU sense.
    ctx->set_transfer_queues(transfer_queues[0] != VK_NULL_HANDLE ? transfer_family : best_family,
                             transfer_queues[0] != VK_NULL_HANDLE ? transfer_queues[0] : queue,
                             transfer_queues[1] != VK_NULL_HANDLE
                                 ? transfer_queues[1]
                                 : (transfer_queues[0] != VK_NULL_HANDLE ? transfer_queues[0] : queue));

    // The staging ring is part of a usable context rather than something acquired lazily: without it cmd.upload has
    // nowhere to write, so a context that cannot allocate one is not worth handing back.
    ctx->_execution = config.execution;
    ctx->_builder_warmup.set_wanted(
        sg::wants_builder_warmup(config.builder_warmup, ctx->metrics.adapter(), raytracing_supported));
    ctx->_native_spirv = config.native_spirv;
    ctx->_native_debug_info = sg::native_debug_info_from_environment(config.native_debug_info);
    if (auto ring = ctx->_upload_inline.initialize(*ctx, config.upload_ring_bytes); ring.has_error())
        return cc::error(cc::move(ring).error());
    if (auto ring = ctx->_download_inline.initialize(*ctx, config.download_ring_bytes); ring.has_error())
        return cc::error(cc::move(ring).error());

    // The async transfer system is part of a usable context for the same reason the inline rings are: ctx.upload has
    // nowhere to stage without it.
    if (auto async = ctx->_upload_async.initialize(*ctx, config.async_upload_window_bytes); async.has_error())
        return cc::error(cc::move(async).error());
    if (auto async = ctx->_download_async.initialize(*ctx, config.async_download_window_bytes); async.has_error())
        return cc::error(cc::move(async).error());

    // The extension was required above, so a missing entry point here is a driver that advertises it without
    // implementing it — worth failing on rather than discovering at the first descriptor write.
    if (!ctx->_descriptor_functions.load(device))
        return cc::error("the device advertises VK_EXT_descriptor_buffer but does not export its entry points");

    if (auto heap
        = ctx->_descriptor_heap.initialize(*ctx, config.descriptor_heap_bytes, config.descriptor_transient_fraction);
        heap.has_error())
        return cc::error(cc::move(heap).error());

    // Now that the context exists it can own the messenger and receive its messages.
    // Best-effort, like the layer itself: without it validation still reaches the log, just not a listener.
    if (enable_validation)
    {
        auto ctx_dbg_info = dbg_info;
        ctx_dbg_info.pUserData = ctx.get();
        auto create_fn
            = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
        if (create_fn && create_fn(instance, &ctx_dbg_info, nullptr, &messenger) == VK_SUCCESS)
            ctx->set_debug_messenger(messenger);
    }

    ctx->debug_windows().create();
    return context_handle(cc::move(ctx));
}
} // namespace sg

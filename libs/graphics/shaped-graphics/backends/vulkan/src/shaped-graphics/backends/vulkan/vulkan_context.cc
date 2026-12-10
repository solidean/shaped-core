// vulkan_context: device-level lifetime bodies (shutdown / teardown) plus small shared helpers.
// Bring-up lives in vulkan_context.create.cc, the epoch bodies in vulkan_epoch.cc.

#include <clean-core/common/log.hh>
#include <clean-core/record/domain.hh>
#include <clean-core/string/string.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/context/impl/forward_waits.hh>
#include <shaped-graphics/exceptions.hh>

namespace sg::backend::vulkan
{
CC_REC_DEFINE_DOMAIN(g_rec_domain, "sg.vulkan");

char const* vk_result_name(VkResult r)
{
    switch (r)
    {
    // 1.0 success codes
    case VK_SUCCESS:
        return "VK_SUCCESS";
    case VK_NOT_READY:
        return "VK_NOT_READY";
    case VK_TIMEOUT:
        return "VK_TIMEOUT";
    case VK_EVENT_SET:
        return "VK_EVENT_SET";
    case VK_EVENT_RESET:
        return "VK_EVENT_RESET";
    case VK_INCOMPLETE:
        return "VK_INCOMPLETE";
    // 1.0 error codes
    case VK_ERROR_OUT_OF_HOST_MEMORY:
        return "VK_ERROR_OUT_OF_HOST_MEMORY";
    case VK_ERROR_OUT_OF_DEVICE_MEMORY:
        return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
    case VK_ERROR_INITIALIZATION_FAILED:
        return "VK_ERROR_INITIALIZATION_FAILED";
    case VK_ERROR_DEVICE_LOST:
        return "VK_ERROR_DEVICE_LOST";
    case VK_ERROR_MEMORY_MAP_FAILED:
        return "VK_ERROR_MEMORY_MAP_FAILED";
    case VK_ERROR_LAYER_NOT_PRESENT:
        return "VK_ERROR_LAYER_NOT_PRESENT";
    case VK_ERROR_EXTENSION_NOT_PRESENT:
        return "VK_ERROR_EXTENSION_NOT_PRESENT";
    case VK_ERROR_FEATURE_NOT_PRESENT:
        return "VK_ERROR_FEATURE_NOT_PRESENT";
    case VK_ERROR_INCOMPATIBLE_DRIVER:
        return "VK_ERROR_INCOMPATIBLE_DRIVER";
    case VK_ERROR_TOO_MANY_OBJECTS:
        return "VK_ERROR_TOO_MANY_OBJECTS";
    case VK_ERROR_FORMAT_NOT_SUPPORTED:
        return "VK_ERROR_FORMAT_NOT_SUPPORTED";
    case VK_ERROR_FRAGMENTED_POOL:
        return "VK_ERROR_FRAGMENTED_POOL";
    case VK_ERROR_UNKNOWN:
        return "VK_ERROR_UNKNOWN";
    // promoted in 1.1
    case VK_ERROR_OUT_OF_POOL_MEMORY:
        return "VK_ERROR_OUT_OF_POOL_MEMORY";
    case VK_ERROR_INVALID_EXTERNAL_HANDLE:
        return "VK_ERROR_INVALID_EXTERNAL_HANDLE";
    // promoted in 1.2
    case VK_ERROR_FRAGMENTATION:
        return "VK_ERROR_FRAGMENTATION";
    case VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS:
        return "VK_ERROR_INVALID_OPAQUE_CAPTURE_ADDRESS";
    default:
        return "VK_RESULT_<unknown>";
    }
}

// One validation message, to the installed callback or to the log.
// The layer already decided how bad it is, so the severity maps straight across rather than flattening onto one level.
void vulkan_context::dispatch_validation_message(vulkan_message_severity severity, cc::string_view message)
{
    if (_message_callback)
    {
        _message_callback(severity, message);
        return;
    }

    // A hazard between two copies is only diagnosable with their ranges and order, which the message lacks.
    auto const windows = message.contains("_AFTER_WRITE") ? cc::format("\n{}", describe_recent_transfer_windows(message))
                                                          : cc::string();

    switch (severity)
    {
    case vulkan_message_severity::error:
        CC_LOG_ERROR("validation: {}{}", message, windows);
        break;
    case vulkan_message_severity::warning:
        CC_LOG_WARNING("validation: {}{}", message, windows);
        break;
    case vulkan_message_severity::info:
        CC_LOG_INFO("validation: {}", message);
        break;
    case vulkan_message_severity::verbose:
        CC_LOG_DEBUG("validation: {}", message);
        break;
    }
}

u32 vulkan_context::find_memory_type(u32 type_bits, VkMemoryPropertyFlags properties) const
{
    // The device's memory types never change, so they are queried once at construction rather than per allocation.
    for (u32 i = 0; i < _memory_properties.memoryTypeCount; ++i)
        if ((type_bits & (1u << i)) && (_memory_properties.memoryTypes[i].propertyFlags & properties) == properties)
            return i;
    return UINT32_MAX;
}

u32 vulkan_context::find_rebar_memory_type() const
{
    auto largest = UINT32_MAX;
    for (u32 i = 0; i < _memory_properties.memoryHeapCount; ++i)
    {
        auto const& heap = _memory_properties.memoryHeaps[i];
        if ((heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) != 0
            && (largest == UINT32_MAX || heap.size > _memory_properties.memoryHeaps[largest].size))
            largest = i;
    }
    if (largest == UINT32_MAX)
        return UINT32_MAX;

    VkMemoryPropertyFlags const wanted = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                                       | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // AMD's device-coherent types are uncached on the GPU as well, and invalid without their extension.
    VkMemoryPropertyFlags const refused
        = VK_MEMORY_PROPERTY_DEVICE_COHERENT_BIT_AMD | VK_MEMORY_PROPERTY_DEVICE_UNCACHED_BIT_AMD;
    auto cached = UINT32_MAX;
    for (u32 i = 0; i < _memory_properties.memoryTypeCount; ++i)
    {
        auto const& type = _memory_properties.memoryTypes[i];
        if (type.heapIndex != largest || (type.propertyFlags & wanted) != wanted || (type.propertyFlags & refused) != 0)
            continue;
        // the CPU only writes, which a write-combined type does best
        if ((type.propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) == 0)
            return i;
        if (cached == UINT32_MAX)
            cached = i;
    }
    return cached;
}

bool vulkan_context::note_device_lost_if_lost(VkResult r, char const* what)
{
    if (r != VK_ERROR_DEVICE_LOST)
        return false;
    mark_device_lost(cc::format("{} ({})", what, vk_result_name(r)));
    return true;
}

void vulkan_context::shutdown_no_throw() noexcept
{
    // The teardown still has to run, and nothing above a destructor can act on a failure, so the only honest outcome
    // is to finish and say what happened.
    // A lost device is the case this exists for: the drain below throws sg::device_lost_exception, and a destructor
    // running inside that same exception's unwind would terminate the process instead of letting the caller's handler see it.
    try
    {
        shutdown();
    }
    catch (sg::device_lost_exception const& e)
    {
        CC_LOG_ERROR("context shutdown on a lost device: {}", e.reason());
    }
    catch (sg::exception const& e)
    {
        CC_LOG_ERROR("context shutdown failed: {}", e.message());
    }
    catch (...)
    {
        CC_LOG_ERROR("context shutdown failed with an unknown exception");
    }

    // Whatever threw, the context must not look live to the base destructor's assert.
    _is_shut_down = true;
}

void vulkan_context::shutdown()
{
    if (_is_shut_down)
        return;

    // before the lock, so the 18 s compile it may still be in never holds every other device's creation
    _builder_warmup.join();

    // The teardown half of the exclusion the creation path takes; see shaped-graphics/context/impl/device_lifecycle.hh.
    // Taken for the whole shutdown rather than around vkDestroyDevice alone: the drain above it submits, and a
    // ray-tracing build starting between the drain and the destroy would reopen the window.
    sg::impl::device_lifecycle_hold const lifecycle;

    // Release per-context routine instances first: they may cache epoch/allocator-managed resources
    // (e.g. an init_once buffer) that must be freed before the resource systems below are torn down.
    routines.clear();

    // The transient bump heap is device memory, so it goes before the device does.
    // Released before the final drain rather than after, so the epoch that retires below also reclaims whatever the
    // heap's destruction staged.
    release_transient_heap();

    // The pipeline cache holds binding-group layouts and pipelines, which are device objects with no reference to the
    // device — so the cache, not the caller, is what would outlive it.
    release_cached_pipelines();

    // The async transfer systems go BEFORE the final drain, not after.
    //
    // A resource released while a transfer-queue copy still names it is put back for a later cycle rather than freed
    // (see vulkan_expiring_resource::copy_wait), and the drain below is the last cycle there is — so anything still
    // waiting on a copy at that point would be re-staged and never reclaimed.
    // Shutting these down first settles every transfer, which makes every copy_wait satisfied by the time the drain
    // looks at it.
    if (_device != VK_NULL_HANDLE)
    {
        // the open epoch's shader records, read back while the download path still runs, and the windows released so
        // the drain below reclaims them
        if (_epoch_timeline != VK_NULL_HANDLE)
        {
            advance_epoch();
            release_debug_windows();
        }
        _software_pool.shutdown();
        _upload_async.shutdown();
        _download_async.shutdown();
    }

    // Close the final epoch and drain: this frees every resource (in-flight and staged) and runs finalizers
    // before the device is released.
    // Externally synchronized: no create/submit/drop may run concurrently with shutdown.
    if (_device != VK_NULL_HANDLE && _epoch_timeline != VK_NULL_HANDLE)
    {
        advance_epoch();
        drain_at_shutdown();
    }

    if (_device != VK_NULL_HANDLE)
    {
        // Before the device goes idle rather than after: stopping wakes the waiter with an empty submit, and that submit
        // must have finished before the timeline it raises is destroyed below.
        if (_completion_waiter != nullptr)
            _completion_waiter->stop();
        stop_completion_signals();
        _queue_guard.lock([&](int&) { vkDeviceWaitIdle(_device); });

        // Before the device: the ring holds a buffer and a mapped allocation on it.
        _upload_inline.shutdown();
        _download_inline.shutdown(); // drains its actor first, which memcpys out of the ring
        _descriptor_heap.shutdown();

        // Views and samplers are device objects a descriptor names, so they go before the device too.
        _image_views.shutdown();
        _samplers.shutdown();

        _query_system.shutdown(); // VkQueryPools are device objects like any other

        // The transfer timelines the pool still holds.
        // A group a live resource still references destroys its own.
        _group_pool.shutdown();

        // Every command pool is idle now (the drain retired every in-flight epoch, returning pools to
        // the free set); destroy them before the device.
        _command_pools.lock(
            [&](vulkan_command_pool_set& p)
            {
                for (auto& cp : p.free)
                    vkDestroyCommandPool(_device, cp.pool, nullptr);
                p.free = {};
                p.in_epoch = {};
            });

        if (_completion_wake_timeline != VK_NULL_HANDLE)
        {
            vkDestroySemaphore(_device, _completion_wake_timeline, nullptr);
            _completion_wake_timeline = VK_NULL_HANDLE;
        }
        if (_submission_timeline != VK_NULL_HANDLE)
        {
            vkDestroySemaphore(_device, _submission_timeline, nullptr);
            _submission_timeline = VK_NULL_HANDLE;
        }
        if (_epoch_timeline != VK_NULL_HANDLE)
        {
            vkDestroySemaphore(_device, _epoch_timeline, nullptr);
            _epoch_timeline = VK_NULL_HANDLE;
        }

        {
            sg::impl::device_driver_barrier const barrier; // see context/impl/forward_waits.hh
            vkDestroyDevice(_device, nullptr);             // _queue is owned by the device
        }
        _device = VK_NULL_HANDLE;
    }

    if (_debug_messenger != VK_NULL_HANDLE)
    {
        auto fn
            = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(_instance, "vkDestroyDebugUtilsMessengerEXT");
        if (fn)
            fn(_instance, _debug_messenger, nullptr);
        _debug_messenger = VK_NULL_HANDLE;
    }

    if (_instance != VK_NULL_HANDLE)
    {
        vkDestroyInstance(_instance, nullptr); // _physical_device is owned by the instance
        _instance = VK_NULL_HANDLE;
    }

    _is_shut_down = true;
}

void vulkan_context::set_debug_name(VkObjectType type, u64 handle, cc::string_view name) const
{
    if (_debug_utils.set_object_name == nullptr || handle == 0)
        return;
    auto text = cc::string(name);
    auto const info = VkDebugUtilsObjectNameInfoEXT{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .objectType = type,
        .objectHandle = handle,
        .pObjectName = text.c_str_materialize(),
    };
    _debug_utils.set_object_name(_device, &info);
}
} // namespace sg::backend::vulkan

cc::result<sg::gpu_memory_usage> sg::backend::vulkan::vulkan_context::query_gpu_memory() const
{
    if (_physical_device == VK_NULL_HANDLE)
        return cc::error("no physical device");

    // VK_EXT_memory_budget is what turns the heap sizes into a live budget.
    // Without it vulkan reports only how big the heaps ARE, which says nothing about what is left.
    // So this refuses rather than reporting a static number as a reading.
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget = {};
    budget.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT;

    VkPhysicalDeviceMemoryProperties2 properties = {};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    properties.pNext = &budget;

    vkGetPhysicalDeviceMemoryProperties2(_physical_device, &properties);

    auto out = sg::gpu_memory_usage();
    auto any = false;
    for (u32 i = 0; i < properties.memoryProperties.memoryHeapCount; ++i)
    {
        if ((properties.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) == 0)
            continue;

        // A driver without the extension leaves these zero, which is how the refusal below is detected: a real device
        // with a real budget never reports zero for every device-local heap.
        out.budget_bytes += i64(budget.heapBudget[i]);
        out.current_usage_bytes += i64(budget.heapUsage[i]);
        any = true;
    }

    if (!any || out.budget_bytes == 0)
        return cc::error("VK_EXT_memory_budget is unavailable, so this device reports no memory budget");

    return out;
}

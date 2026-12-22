#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/string/string.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/vulkan/fwd.hh>
#include <shaped-graphics/backends/vulkan/vulkan_binding_group.hh>
#include <shaped-graphics/backends/vulkan/vulkan_binding_group_layout.hh>
#include <shaped-graphics/backends/vulkan/vulkan_buffer.hh>
#include <shaped-graphics/backends/vulkan/vulkan_command_list.hh>
#include <shaped-graphics/backends/vulkan/vulkan_common.hh>
#include <shaped-graphics/backends/vulkan/vulkan_completion_group.hh>
#include <shaped-graphics/backends/vulkan/vulkan_compute_pipeline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_descriptor_functions.hh>
#include <shaped-graphics/backends/vulkan/vulkan_descriptor_heap.hh>
#include <shaped-graphics/backends/vulkan/vulkan_download_async.hh>
#include <shaped-graphics/backends/vulkan/vulkan_download_inline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_epoch.hh>
#include <shaped-graphics/backends/vulkan/vulkan_memory_heap.hh>
#include <shaped-graphics/backends/vulkan/vulkan_pipeline_layout.hh>
#include <shaped-graphics/backends/vulkan/vulkan_query.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raster_pipeline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raytracing_functions.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raytracing_pipeline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raytracing_shader_table.hh>
#include <shaped-graphics/backends/vulkan/vulkan_sampler.hh>
#include <shaped-graphics/backends/vulkan/vulkan_software_pool.hh>
#include <shaped-graphics/backends/vulkan/vulkan_staging_binding_group.hh>
#include <shaped-graphics/backends/vulkan/vulkan_swapchain.hh>
#include <shaped-graphics/backends/vulkan/vulkan_texture.hh>
#include <shaped-graphics/backends/vulkan/vulkan_upload_async.hh>
#include <shaped-graphics/backends/vulkan/vulkan_upload_inline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_view_desc.hh>
#include <shaped-graphics/binding/compiled_shader.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/context/impl/builder_warmup.hh>
#include <shaped-graphics/context/impl/completion_waiter.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/memory/allocation_info.hh>
#include <shaped-graphics/present/native_window.hh>

#include <atomic>

/// Per-backend creation config for the Vulkan context.
struct sg::backend::vulkan::vulkan_config
{
    /// Enable the Khronos validation layer plus a debug messenger for its messages.
    /// Messages reach set_message_callback when one is installed, and the recording log otherwise — not stderr directly.
    /// Best-effort — skipped if the layer / VK_EXT_debug_utils isn't installed.
    /// Off by default for the same reason as dx12_config::activate_global_debug_layer: it costs real time.
    /// The machinery underneath is NOT the same, though, and the naming difference is the tell.
    /// Vulkan attaches validation to the VkInstance this context creates, so it really is per-context: `false` here means
    /// this context is unvalidated whatever any other context did, and a later context can validate without touching this one.
    /// D3D12 has only a process-wide switch, which is why its flag is named for activating something global.
    bool enable_validation_layers = false;

    /// SGL shaders are SPIR-V that SGL writes itself, and an entry point it has no lowering for yet goes through DXC.
    /// `false` takes the text route, SGL's HLSL through DXC, for every SGL shader of this context.
    bool native_spirv = true;

    /// Ask the driver to keep what it reports of each pipeline it compiles, through VK_KHR_pipeline_executable_properties:
    /// registers, spills, instruction counts, which `compute_pipeline::driver_statistics` hands back.
    /// Off by default, since capturing costs at pipeline creation; a device without the extension reports nothing.
    bool capture_driver_statistics = false;

    /// Ask the driver to keep its forms of each pipeline's code too, its ISA among them, which
    /// `compute_pipeline::driver_representations` hands back; implies `capture_driver_statistics`.
    /// Off by default, since keeping them costs more at pipeline creation than the statistics do.
    bool capture_driver_representations = false;

    /// What SGL's own SPIR-V carries of the source, for RenderDoc (EMIT-257); `SC_SG_NATIVE_DEBUG_INFO` overrides it.
    /// It changes no instruction, only the module's size, and does nothing for what DXC compiles.
    sg::native_debug_info native_debug_info = sg::native_debug_info::none;

    /// Additionally enable the layer's *synchronization* validation, which tracks every resource access across
    /// submissions and reports hazards no other check can see — a read racing an earlier submission's write.
    /// Ignored unless enable_validation_layers is on, and off by default because it costs far more than core
    /// validation: it is the tool for cross-list and cross-queue ordering work rather than a default gate.
    bool enable_sync_validation = false;

    /// Prefer a software (CPU) physical device, e.g. lavapipe.
    /// Only a preference: Vulkan has no guaranteed software device, so this still falls back to hardware when none is present.
    bool prefer_software_device = false;

    /// The physical device with this LUID, in place of sg's own ranking: another context's `sg::adapter_info::luid`, or one of `enumerate_vulkan_adapters`.
    /// Creation fails where no device with a graphics queue has it, rather than falling back to another.
    /// `choose_physical_device` wins where both are set.
    cc::optional<u64> adapter_luid;

    /// Whether anisotropic samplers have their LOD bias corrected so they pick the level dx12 picks on the same GPU.
    /// On by default, which is what lets one sg::sampler look the same on both backends; see `anisotropic_lod_correction`.
    /// Off is for measuring the driver itself, as lod-probe does.
    bool correct_anisotropic_lod = true;

    /// What `execution()` reports: `may_block` for a real renderer, `never_block` to run this context under a browser's rules on the dev box.
    ///
    /// Test-only in intent.
    /// It changes nothing about how the backend waits internally.
    /// It makes sg's own internal waits assert, which is how the suite proves sg and its callers get by awaiting.
    /// The inline rings' back-pressure still parks when a ring is full; issue: feat-sg-never-block-backend-waits lists those waits.
    sg::execution_model execution = sg::execution_model::may_block;

    /// Whether the first use of hardware ray tracing compiles the driver's BVH builder on a thread of its own; see sg::builder_warmup.
    /// The context joins that thread before it shuts down, so a short process that asked for ray tracing waits for the compile there.
    sg::builder_warmup builder_warmup = sg::builder_warmup::automatic;

    /// Capacity of the staging ring behind cmd.upload, in bytes.
    /// One epoch's inline uploads must fit, since the ring is only reclaimed when an epoch retires.
    /// Matches the dx12 backend's default.
    isize upload_ring_bytes = sg::context_upload_scope::default_inline_budget_bytes;

    /// Capacity of the readback ring behind cmd.download, in bytes.
    isize download_ring_bytes = 16 * 1024 * 1024;

    /// Staging window for ctx.upload's transfer-queue system, in bytes.
    /// Three of these are allocated, so CPU staging and GPU copy overlap; an upload larger than one packs across
    /// successive windows.
    isize async_upload_window_bytes = 4 * 1024 * 1024;

    /// The same, for ctx.download's readback windows.
    isize async_download_window_bytes = 4 * 1024 * 1024;

    /// Capacity of the descriptor heap, in bytes, and the share of it reserved for transient binding groups.
    /// Sized in bytes rather than in descriptors because a descriptor's size is a device property.
    /// A bindless group takes its whole table per snapshot, so this must hold several of the largest one.
    isize descriptor_heap_bytes = isize(16) * 1024 * 1024;
    float descriptor_transient_fraction = 0.25f;

    // How a context is created to a spec someone else dictates, such as an XR runtime's.
    // Each is empty by default, and sg then decides alone.

    /// Instance extensions enabled beside sg's own.
    /// Creation fails naming the first one the loader does not offer.
    cc::vector<cc::string> extra_instance_extensions;

    /// Device extensions enabled beside sg's own.
    /// Creation fails naming the first one the chosen device does not offer, rather than choosing another device.
    cc::vector<cc::string> extra_device_extensions;

    /// Creates the instance in place of `vkCreateInstance`, from the create info sg built.
    /// For a runtime that adds what it needs and creates the instance itself, as OpenXR's `xrCreateVulkanInstanceKHR` does.
    /// The instance it hands back in `out` is the context's from then on, and the context destroys it.
    cc::unique_function<VkResult(VkInstanceCreateInfo const& info, VkInstance& out)> create_instance;

    /// The physical device to use, chosen on the instance sg created, in place of sg's own ranking.
    /// VK_NULL_HANDLE fails creation.
    /// It must have a graphics queue family and meet sg's floor like any other device; a device that does not is refused, not replaced.
    cc::unique_function<VkPhysicalDevice(VkInstance instance)> choose_physical_device;

    /// Creates the device in place of `vkCreateDevice`, from the create info sg built.
    /// For a runtime that creates the device itself, as OpenXR's `xrCreateVulkanDeviceKHR` does.
    /// The device it hands back in `out` is the context's from then on, and the context destroys it.
    cc::unique_function<VkResult(VkPhysicalDevice physical_device, VkDeviceCreateInfo const& info, VkDevice& out)> create_device;
};

namespace sg::backend::vulkan
{
/// The Vulkan version every context is created at, and the least a device must report.
/// What a runtime with a version range of its own — OpenXR's graphics requirements — is checked against.
inline constexpr u32 required_api_version = VK_API_VERSION_1_3;
} // namespace sg::backend::vulkan

/// Severity of a validation-layer message, mapped from VkDebugUtilsMessageSeverityFlagBitsEXT.
/// Ordered worst-first so `severity <= vulkan_message_severity::warning` reads as "warning or worse",
/// matching how the dx12 backend's listener is written.
enum class sg::backend::vulkan::vulkan_message_severity
{
    error,
    warning,
    info,
    verbose,
};

/// Vulkan implementation of sg::context.
/// The sg::context virtuals are thin forwarders to the backend-typed create_vulkan_* methods — prefer those when you hold a vulkan_context.
/// Bodies live in the sibling vulkan_*.cc files.
class sg::backend::vulkan::vulkan_context final : public sg::context
{
    // vulkan consumes SPIR-V only.
    static constexpr sg::shader_format k_accepted_shader_formats[] = {sg::shader_format::spirv};

public:
    vulkan_context(VkInstance instance,
                   VkPhysicalDevice physical_device,
                   VkDevice device,
                   VkQueue queue,
                   u32 queue_family_index,
                   VkSemaphore epoch_timeline,
                   VkSemaphore submission_timeline,
                   VkDebugUtilsMessengerEXT debug_messenger)
      : sg::context(sg::backend_kind::vulkan, sg::thread_model::multi_threaded, k_accepted_shader_formats),
        _instance(instance),
        _physical_device(physical_device),
        _device(device),
        _queue(queue),
        _queue_family_index(queue_family_index),
        _epoch_timeline(epoch_timeline),
        _submission_timeline(submission_timeline),
        _debug_messenger(debug_messenger)
    {
        vkGetPhysicalDeviceMemoryProperties(_physical_device, &_memory_properties);
        _rebar_memory_type = find_rebar_memory_type();

        auto features = VkPhysicalDeviceFeatures{};
        vkGetPhysicalDeviceFeatures(_physical_device, &features);
        _extended_image_formats = features.shaderStorageImageExtendedFormats == VK_TRUE;
        // Creation enables each of these wherever the device has it, so what the device has is what is enabled.
        _geometry_shader = features.geometryShader == VK_TRUE;
        _tessellation_shader = features.tessellationShader == VK_TRUE;
        _sample_rate_shading = features.sampleRateShading == VK_TRUE;
        _wireframe_fill = features.fillModeNonSolid == VK_TRUE;
        _independent_blend = features.independentBlend == VK_TRUE;
        _sampler_anisotropy = features.samplerAnisotropy == VK_TRUE;
        _texture_compression_bc = features.textureCompressionBC == VK_TRUE;
        _indirect_first_instance = features.drawIndirectFirstInstance == VK_TRUE;

        // a property rather than a feature: no creation enables it, and SPIR-V asks it of each entry point
        auto vulkan12
            = VkPhysicalDeviceVulkan12Properties{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
        auto properties
            = VkPhysicalDeviceProperties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &vulkan12};
        vkGetPhysicalDeviceProperties2(_physical_device, &properties);
        _float_specials = vulkan12.shaderSignedZeroInfNanPreserveFloat32 == VK_TRUE;
        _float_denormals = vulkan12.shaderDenormPreserveFloat32 == VK_TRUE;

        // A device must have D24S8 or D32S8 as a depth-stencil attachment, and not necessarily the one sg names.
        auto d32s8 = VkFormatProperties{};
        vkGetPhysicalDeviceFormatProperties(_physical_device, VK_FORMAT_D32_SFLOAT_S8_UINT, &d32s8);
        _depth32_float_stencil8 = (d32s8.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) != 0;

        // shaderStorageImageExtendedFormats does not cover bgra8_unorm, whose storage is asked per format.
        auto bgra8 = VkFormatProperties{};
        vkGetPhysicalDeviceFormatProperties(_physical_device, VK_FORMAT_B8G8R8A8_UNORM, &bgra8);
        if ((bgra8.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0)
            _extended_image_formats = false;
        // The 16-bit normalized formats' storage is asked per format too, which only a device without
        // shaderStorageImageExtendedFormats may lack: one lacking it loses both of their image features, since the format
        // is named in the shader and its storage support is all a read-write image of it asks besides.
        // Their sampling, color attachment and blending are optional too, and sg creates a texture of one, of any usage,
        // under extended_image_formats alone, which WebGPU's texture-formats-tier1 makes blendable, so a device lacking
        // any of them loses that feature.
        _readwrite_norm16_image_formats = true;
        _norm16_filtering = true;
        constexpr auto k_norm16_texture_features
            = VkFormatFeatureFlags(VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
                                   | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT);
        for (auto const format : {VK_FORMAT_R16_UNORM, VK_FORMAT_R16_SNORM, VK_FORMAT_R16G16_UNORM,
                                  VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16B16A16_UNORM, VK_FORMAT_R16G16B16A16_SNORM})
        {
            auto properties = VkFormatProperties{};
            vkGetPhysicalDeviceFormatProperties(_physical_device, format, &properties);
            if ((properties.optimalTilingFeatures & k_norm16_texture_features) != k_norm16_texture_features)
                _extended_image_formats = false;
            if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) == 0)
                _readwrite_norm16_image_formats = false;
            if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) == 0)
                _norm16_filtering = false;
        }

        // Linear filtering of the three 32-bit float formats is optional in Vulkan, so it is asked per format.
        _float32_filtering = true;
        for (auto const format : {VK_FORMAT_R32_SFLOAT, VK_FORMAT_R32G32_SFLOAT, VK_FORMAT_R32G32B32A32_SFLOAT})
        {
            auto properties = VkFormatProperties{};
            vkGetPhysicalDeviceFormatProperties(_physical_device, format, &properties);
            if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) == 0)
                _float32_filtering = false;
        }
    }

    [[nodiscard]] sg::impl::software_acceleration_pool* software_pool() override { return &_software_pool; }

    [[nodiscard]] sg::feature_implementation implementation_of_supported(sg::feature f) const override
    {
        return f == sg::feature::ray_tracing_motion_blur ? sg::feature_implementation::emulated
                                                         : sg::feature_implementation::native;
    }

    // Runs shutdown() before the base dtor asserts it, and swallows what shutdown() throws.
    // A lost device makes the drain inside shutdown() throw sg::device_lost_exception, and a destructor reached while
    // that same exception is unwinding would then call std::terminate — turning a recoverable device loss into an
    // abort with no diagnostic, at the exact moment the caller's handler was about to run.
    ~vulkan_context() override
    {
        // before the lock, which the warm-up never waits for: an 18 s compile would hold every other device's creation
        _builder_warmup.join();
        hold_device_lifecycle_until_destroyed();
        shutdown_no_throw();
    }

    // create_vulkan_context fills these in once it has picked a physical device.
    using sg::context::set_adapter_info;

    /// The native objects this context runs on, for whoever must name them to another API, such as an XR runtime's session.
    /// All are owned by the context and outlive nothing it does not.
    /// **The queue is externally synchronized**: anything else that submits to it, or calls an API that does, holds `queue_guard()` meanwhile.
    [[nodiscard]] VkInstance instance() const { return _instance; }
    [[nodiscard]] VkPhysicalDevice physical_device() const { return _physical_device; }
    [[nodiscard]] VkDevice device() const { return _device; }
    [[nodiscard]] VkQueue queue() const { return _queue; }

    /// The context's stat totals, for the transfer systems that count into them.
    [[nodiscard]] sg::impl::stat_totals& stat_totals() { return _stats; }

    /// Whether this device has the ray-tracing extensions, which are optional above the required floor.
    /// Read by every command list's cmd.raytracing.is_supported(), so a device without them reports honestly
    /// rather than the backend hardcoding an answer.
    [[nodiscard]] bool is_raytracing_supported() const { return _raytracing_supported; }

    // Set once by create_vulkan_context, before the context is handed out; never changes afterwards.
    void set_raytracing_supported(bool supported) { _raytracing_supported = supported; }

    /// Whether this context has started its BVH builder's warm-up (sg::builder_warmup); it never stops being true.
    [[nodiscard]] bool builder_warmup_started() const { return _builder_warmup.is_started(); }

    /// What every anisotropic sampler's LOD bias gains on this device: `anisotropic_lod_correction` of its adapter, or 0
    /// where `vulkan_config::correct_anisotropic_lod` was off.
    [[nodiscard]] float anisotropic_lod_correction(float max_anisotropy) const;

    // Set once by create_vulkan_context, before the first sampler exists; never changes afterwards.
    void set_correct_anisotropic_lod(bool correct) { _correct_anisotropic_lod = correct; }
    /// Whether VK_NV_cluster_acceleration_structure is enabled, with its entry points loaded: sg::feature::clustered_geometry.
    [[nodiscard]] bool is_clustered_geometry_supported() const { return _clusters.has_value(); }
    /// The device's cluster limits and alignments, which only a context with clustered geometry has.
    [[nodiscard]] VkPhysicalDeviceClusterAccelerationStructurePropertiesNV const& cluster_properties() const
    {
        return _clusters.value();
    }

    /// Whether VK_EXT_opacity_micromap is enabled, with its entry points loaded: sg::feature::opacity_micromap.
    [[nodiscard]] bool is_opacity_micromap_supported() const { return _opacity_micromap.has_value(); }

    /// The deepest subdivision level the device takes in a 4-state and in a 2-state map; only where micromaps are supported.
    [[nodiscard]] VkPhysicalDeviceOpacityMicromapPropertiesEXT const& opacity_micromap_properties() const
    {
        return _opacity_micromap.value();
    }

    /// The VkBufferUsageFlags a buffer of `usage` is created with, here and by every requirements probe alike.
    /// Where micromaps are enabled, an acceleration-structure usage carries its micromap twin too, so one buffer serves either build.
    [[nodiscard]] VkBufferUsageFlags vk_buffer_usage(sg::buffer_usages usage) const;

    /// The alignment a buffer of `usage` is placed at, here and by every requirements probe alike: `required`, raised
    /// to what Vulkan demands of the addresses a use reads through, which no memory requirement reports.
    [[nodiscard]] isize vk_buffer_alignment(sg::buffer_usages usage, VkDeviceSize required) const;

    /// Serializes every queue operation on this device.
    ///
    /// **Vulkan queues are externally synchronized; D3D12's are free-threaded.**
    /// That is invisible until a second thread submits — and async transfer is exactly that, with two copy actors
    /// submitting while the app submits graphics work.
    /// Per-queue locks would cover vkQueueSubmit, but vkDeviceWaitIdle needs *every* queue at once, so one device-wide
    /// guard is both simpler and the only thing that makes an idle-wait safe.
    ///
    /// Contention is not the concern it looks: a submit is a short call, and the work it queues runs outside the lock.
    [[nodiscard]] cc::mutex<int>& queue_guard() const { return _queue_guard; }

    /// The queues async transfer runs on, and the family they belong to.
    ///
    /// Upload and download want separate queues, because a wait stalls everything behind it in a queue's FIFO — an
    /// upload deferred behind a graphics submission would otherwise hold up an unrelated download queued after it.
    /// Where the device could not give two they are the same queue, and where it could give none they are the
    /// graphics queue: async transfer stays correct either way, and only its concurrency degrades.
    [[nodiscard]] VkQueue upload_queue() const { return _upload_queue; }
    [[nodiscard]] VkQueue download_queue() const { return _download_queue; }
    [[nodiscard]] u32 transfer_queue_family() const { return _transfer_queue_family; }
    [[nodiscard]] u32 queue_family_index() const { return _queue_family_index; }

    /// Whether hostQueryReset was enabled, which is how the query system resets a pool.
    [[nodiscard]] bool supports_host_query_reset() const { return _host_query_reset; }
    void set_host_query_reset(bool supported) { _host_query_reset = supported; }

    /// Whether the transfer queues are genuinely separate from the graphics queue.
    /// False means a copy competes with rendering for the same queue, which is worth knowing before blaming a
    /// transfer for a frame-time spike.
    [[nodiscard]] bool has_dedicated_transfer_queue() const { return _transfer_queue_family != _queue_family_index; }

    /// `family` is the family the queues actually came from, which is the graphics family where the device could
    /// spare none — so `has_dedicated_transfer_queue` reads it rather than the family that was preferred.
    void set_transfer_queues(u32 family, VkQueue upload, VkQueue download)
    {
        _transfer_queue_family = family;
        _upload_queue = upload;
        _download_queue = download;
    }

    /// Whether this context can create a swapchain at all, and whether it can do so without a window.
    /// Both are instance/device facts settled at creation, so a create_swapchain failure is reported rather than
    /// discovered at the first present.
    ///
    /// Headless needs BOTH halves: VK_EXT_headless_surface for the surface, and VK_KHR_swapchain for the chain over
    /// it — so the answer folds them rather than reporting the surface alone, which `create` would then refuse.
    [[nodiscard]] bool is_swapchain_supported() const { return _swapchain_supported; }
    [[nodiscard]] bool is_headless_present_supported() const
    {
        return _headless_surface_supported && _swapchain_supported;
    }

    [[nodiscard]] sg::execution_model execution() const override { return _execution; }
    [[nodiscard]] bool prefers_native_spirv() const override { return _native_spirv; }
    [[nodiscard]] bool draws_mesh_polyfill() const override { return true; }
    [[nodiscard]] sg::native_debug_info native_debug_info() const override { return _native_debug_info; }

    /// Vulkan has every stage sg models, and most of the rest are device facts.
    [[nodiscard]] bool supports(sg::feature f) const override
    {
        switch (f)
        {
        // One probe answers both: DXC writes the RayQueryKHR capability into every ray-tracing SPIR-V module, so a
        // device with the pipeline and without ray query could not load what the pipeline path compiles to.
        case sg::feature::ray_query:
        case sg::feature::raytracing_pipeline:
            return is_raytracing_supported();
        case sg::feature::timestamp_query:
            return _query_system.supports_timestamps();
        case sg::feature::headless_present:
            return is_headless_present_supported();
        case sg::feature::geometry_shader:
            return _geometry_shader;
        case sg::feature::tessellation_shader:
            return _tessellation_shader;
        case sg::feature::mesh_shader:
            return _mesh_shader;
        case sg::feature::binding_arrays:
        case sg::feature::readwrite_image_formats:
        case sg::feature::unaligned_block_compression:
        case sg::feature::multisampled_array_textures:
            return true;
        case sg::feature::texture_compression_bc:
            return _texture_compression_bc;
        case sg::feature::indirect_first_instance:
            return _indirect_first_instance;
        case sg::feature::primitive_index:
            // SPIR-V's PrimitiveId in a fragment shader needs the Geometry capability, which the device feature grants.
            return _geometry_shader;
        case sg::feature::sample_rate_shading:
            return _sample_rate_shading;
        case sg::feature::wireframe_fill:
            return _wireframe_fill;
        case sg::feature::independent_blend:
            return _independent_blend;
        case sg::feature::depth32_float_stencil8:
            return _depth32_float_stencil8;
        case sg::feature::float32_filtering:
            return _float32_filtering;
        case sg::feature::extended_image_formats:
            return _extended_image_formats;
        case sg::feature::readwrite_norm16_image_formats:
            return _readwrite_norm16_image_formats && _extended_image_formats;
        case sg::feature::norm16_filtering:
            return _norm16_filtering;
        case sg::feature::shader_f16:
            return _shader_f16;
        case sg::feature::shader_int16:
            return _shader_int16;
        case sg::feature::shader_int64:
            return _shader_int64;
        case sg::feature::shader_f64:
            return _shader_f64;
        case sg::feature::shader_int64_atomics:
        case sg::feature::shader_int64_min_max_atomics:
            return _shader_int64_atomics;
        case sg::feature::shader_shared_int64_atomics:
            return _shader_shared_int64_atomics;
        case sg::feature::unbounded_binding_arrays:
            return _unbounded_binding_arrays;
        case sg::feature::subgroups:
            return _subgroups;
        case sg::feature::vertex_layer_output:
            return _vertex_layer_output;
        case sg::feature::indirect_draw_count:
            return _indirect_draw_count;
        case sg::feature::float_atomic_add:
            return _float_atomic_add;
        case sg::feature::quad_control:
            return _quad_control;
        case sg::feature::multi_viewport:
            return _multi_viewport;
        case sg::feature::shader_execution_reordering:
            return _shader_execution_reordering;
        case sg::feature::float_specials:
            return _float_specials;
        case sg::feature::float_denormals:
            return _float_denormals;
        case sg::feature::view_instancing:
            return _view_instancing;
        case sg::feature::pixel_view_read_workaround:
            return false;
        case sg::feature::ray_tracing_motion_blur:
            // VK_NV_ray_tracing_motion_blur reaches a pipeline's trace alone, which no SGL text writes yet, so a
            // package's SOFTWARE_TRACE walks it in software
            return is_raytracing_supported();
        case sg::feature::vertex_pipeline_stores:
            return _vertex_pipeline_stores;
        case sg::feature::early_depth_test:
            // `EarlyFragmentTests` is a core execution mode
            return true;
        case sg::feature::clip_distances:
            return _clip_distances;
        // SPIR-V's `Coherent` decoration is core, and storage-image atomics on r32 integer formats are required.
        // BaseInstance is the DrawParameters capability, which creation requires `shaderDrawParameters` for.
        case sg::feature::device_coherence:
        case sg::feature::image_atomics:
        case sg::feature::first_instance:
        // `HelperInvocation` is a core built-in; `OpAtomicCompareExchange` is strong, so no loop asks it
        case sg::feature::helper_lane_query:
            return true;
        case sg::feature::opacity_micromap:
            return is_opacity_micromap_supported();
        case sg::feature::partitioned_tlas:
            return _partitioned_tlas;
        case sg::feature::clustered_geometry:
            return _clusters.has_value();
        case sg::feature::gpu_written_tlas:
            // a TLAS build reads its VkAccelerationStructureInstanceKHRs from a buffer, whoever wrote them
            return is_raytracing_supported();
        case sg::feature::rebar:
            return _rebar_memory_type != UINT32_MAX;
        case sg::feature::nonuniform_atomic_workaround:
            // docs/bugs-external/nonuniform-indexed-atomics-count-other-lanes
            return !metrics.adapter().is_software
                && (metrics.adapter().vendor_id == 0x8086 || metrics.adapter().vendor_id == 0x1002);
        case sg::feature::nonuniform_length_workaround:
            // docs/bugs-external/amd-vulkan-nonuniform-array-length-reads-first-lane
            return !metrics.adapter().is_software && metrics.adapter().vendor_id == 0x1002;
        case sg::feature::float_round_trip_workaround:
            // NIR's algebraic pass folds an inexact f2f of an f2f, so every Mesa driver does
            return cc::string_view(metrics.adapter().driver_info).starts_with("Mesa");
        case sg::feature::float3_table_workaround:
        {
            // docs/bugs-external/nvidia-vulkan-vec3-struct-array-composite-misplaced: seen on 617.14 and 621.47, not 610.88
            auto const& adapter = metrics.adapter();
            return !adapter.is_software && adapter.vendor_id == 0x10de && adapter.release.has_value()
                && adapter.release.value() > sg::driver_release{.major = 610, .minor = 88};
        }
        case sg::feature::ray_query_load_workaround:
            // SGL's SPIR-V keeps such a branch as written: the hang is AMD's dx12 driver's
            return false;
        }
        return false;
    }

    /// Whether this instance can create a surface for `platform`.
    /// False for one whose extension the loader does not offer, and for one this build was compiled without — a
    /// windowed swapchain then reports that rather than failing somewhere less legible.
    [[nodiscard]] bool is_window_platform_supported(sg::window_platform platform) const
    {
        return _window_platform_supported[int(platform)];
    }

    void set_window_platform_supported(sg::window_platform platform, bool supported)
    {
        _window_platform_supported[int(platform)] = supported;
    }

    void set_presentation_support(bool swapchain, bool headless_surface)
    {
        _swapchain_supported = swapchain;
        _headless_surface_supported = headless_surface;
    }

    /// Descriptor sizes and offset alignment for this device, read once at creation.
    /// The bind path sizes every descriptor range from these, since a descriptor's size is a device property rather
    /// than something the API fixes.
    [[nodiscard]] VkPhysicalDeviceDescriptorBufferPropertiesEXT const& descriptor_buffer_properties() const
    {
        return _descriptor_buffer_properties;
    }

    /// The device's core properties, read once at creation.
    /// The pipeline path needs the vendor, device and cache UUID to tell whether a serialized cache blob is one this
    /// device will actually use.
    [[nodiscard]] VkPhysicalDeviceProperties const& device_properties() const { return _device_properties; }
    /// How many records one indirect draw call may take: 1 without `multiDrawIndirect`, which creation enables wherever the device has it.
    [[nodiscard]] isize max_draw_indirect_count() const
    {
        return isize(_device_properties.limits.maxDrawIndirectCount);
    }

    void set_device_properties(VkPhysicalDeviceProperties const& props) { _device_properties = props; }

    /// The device's acceleration-structure limits, read once at creation.
    /// A build needs the scratch alignment from here, which is a device property rather than a portable constant.
    [[nodiscard]] VkPhysicalDeviceAccelerationStructurePropertiesKHR const& acceleration_structure_properties() const
    {
        return _acceleration_structure_properties;
    }

    /// The device's ray-tracing pipeline limits — shader-group handle size and the shader-table alignments.
    [[nodiscard]] VkPhysicalDeviceRayTracingPipelinePropertiesKHR const& raytracing_pipeline_properties() const
    {
        return _raytracing_pipeline_properties;
    }

    void set_raytracing_properties(VkPhysicalDeviceAccelerationStructurePropertiesKHR const& accel,
                                   VkPhysicalDeviceRayTracingPipelinePropertiesKHR const& pipeline)
    {
        _acceleration_structure_properties = accel;
        _raytracing_pipeline_properties = pipeline;
        _acceleration_structure_properties.pNext = nullptr; // the chain it was queried through does not outlive creation
        _raytracing_pipeline_properties.pNext = nullptr;
    }

    void set_descriptor_buffer_properties(VkPhysicalDeviceDescriptorBufferPropertiesEXT const& props)
    {
        _descriptor_buffer_properties = props;
        _descriptor_buffer_properties.pNext = nullptr; // the chain it was queried through does not outlive creation
    }

    /// Routes this instance's validation messages to `callback` instead of the log.
    /// Only ever called when the context was created with enable_validation_layers, and only for messages raised
    /// after creation returned — the instance's own create/destroy messages go to the log either way.
    /// The layer raises a message on whatever thread provoked it, and this setter is not synchronized against that:
    /// set it before the context is driven from a second thread.
    /// An empty function restores the log default.
    ///
    /// Unlike dx12's, this is genuinely per-context: a Vulkan messenger belongs to one VkInstance and delivers only
    /// that instance's messages, so silencing one context leaves every other context's listener untouched.
    /// dx12 needs a thread-scoped guard instead because D3D12 was observed handing one message to every callback in
    /// the process; that is a runtime behaviour of its debug layer rather than a difference in how the two register.
    void set_message_callback(cc::unique_function<void(vulkan_message_severity, cc::string_view)> callback)
    {
        _message_callback = cc::move(callback);
    }

    // Set by create_vulkan_context once the context exists, so the messenger can carry it as user data.
    void set_debug_messenger(VkDebugUtilsMessengerEXT messenger) { _debug_messenger = messenger; }

    /// The last windows both transfer systems submitted, for reading a synchronization-validation hazard against.
    /// A message names the command buffer and the resource; this adds the ranges, the slots and the order.
    [[nodiscard]] cc::string describe_recent_transfer_windows(cc::string_view message)
    {
        return _upload_async.describe_recent_windows(message) + _download_async.describe_recent_windows(message);
    }

    // Delivers one validation message to the installed callback, or to the log when none is installed.
    // Called from the debug messenger; body in vulkan_context.cc.
    void dispatch_validation_message(vulkan_message_severity severity, cc::string_view message);

    // backend-typed API — prefer these when you already hold a vulkan_context

    [[nodiscard]] cc::result<std::unique_ptr<vulkan_command_list>> create_vulkan_command_list();
    /// `extra_usage` is backend-internal, for a Vulkan usage sg has no vocabulary for.
    /// The one caller is the ray-tracing shader table, whose buffer must carry SHADER_BINDING_TABLE_BIT_KHR — a bit
    /// sg::buffer_usage deliberately does not model, since the table is its own abstraction rather than a buffer kind
    /// (see the note in shaped-graphics/types.hh).
    /// `memory_type` overrides the device-local type a dedicated buffer would get; a placed one lives in its heap's.
    [[nodiscard]] cc::result<vulkan_buffer_handle> create_vulkan_buffer(isize size_in_bytes,
                                                                        sg::buffer_usages usage,
                                                                        sg::allocation_info const& alloc,
                                                                        VkBufferUsageFlags extra_usage = 0,
                                                                        u32 memory_type = UINT32_MAX);

    /// A dedicated buffer in `_rebar_memory_type`, mapped for its whole life; only where that type exists.
    [[nodiscard]] cc::result<sg::rebar_allocation> create_vulkan_rebar_buffer(isize size_in_bytes,
                                                                              sg::buffer_usages usage);
    [[nodiscard]] cc::result<vulkan_texture_handle> create_vulkan_texture(sg::texture_description const& desc,
                                                                          sg::allocation_info const& alloc);
    /// An sg texture over an image someone else created, such as an XR runtime's swapchain image.
    ///
    /// `layout` is the layout the image is in when the first list using the texture runs, and sg tracks it from there;
    /// `undefined` makes the first list transition it out of UNDEFINED, discarding its contents, as for any new texture.
    /// Hand it back in the layout its owner expects with `cmd.ensure_layout`, since sg leaves it where the last list did.
    /// The texture never destroys the image, so the image must outlive it and every list that used it.
    /// Vulkan cannot be asked an image's shape, so `desc` must be the one it was created with; nothing checks it.
    [[nodiscard]] cc::result<vulkan_texture_handle> wrap_vulkan_texture(VkImage image,
                                                                        sg::texture_description const& desc,
                                                                        sg::texture_layout layout);

    /// The VkImage a texture of `desc` is, created with no memory bound: what create_vulkan_texture binds, and what a heap asks requirements of.
    [[nodiscard]] cc::result<VkImage> create_vk_image(sg::texture_description const& desc);
    sg::submission_token submit_vulkan_command_list(std::unique_ptr<vulkan_command_list> cmd);
    void drop_vulkan_command_list(std::unique_ptr<vulkan_command_list> cmd);

    // The drop cleanup on an unsubmitted list: return its pool, release its slot, drop the open-list count.
    // Shared by drop_vulkan_command_list and the destructor's auto-drop — do not call directly, go through drop_vulkan_command_list.
    void reclaim_unsubmitted_command_list(vulkan_command_list& cmd);

    // Hands the attachment views `cmd` created to the current epoch, which destroys them once it retires.
    // Submit and drop both call it; see acquire_attachment_view.
    void retire_attachment_views(vulkan_command_list& cmd);

    // sg::context overrides — forward to the backend-typed methods above.
    // The static_cast down is sound: backends never mix.

    [[nodiscard]] cc::result<std::unique_ptr<sg::command_list>> try_create_command_list() override
    {
        return cc::result<std::unique_ptr<sg::command_list>>(create_vulkan_command_list());
    }

    [[nodiscard]] cc::result<sg::raw_buffer_handle> try_create_raw_buffer(isize size_in_bytes,
                                                                          sg::buffer_usages usage,
                                                                          sg::allocation_info const& alloc) override
    {
        return cc::result<sg::raw_buffer_handle>(create_vulkan_buffer(size_in_bytes, usage, alloc));
    }

    [[nodiscard]] cc::result<sg::rebar_allocation> try_create_rebar_buffer(isize size_in_bytes,
                                                                           sg::buffer_usages usage) override
    {
        return create_vulkan_rebar_buffer(size_in_bytes, usage);
    }

    [[nodiscard]] cc::result<sg::raw_texture_handle> try_create_raw_texture(sg::texture_description const& desc,
                                                                            sg::allocation_info const& alloc) override
    {
        return cc::result<sg::raw_texture_handle>(create_vulkan_texture(desc, alloc));
    }

    // Device-local memory a buffer can be placed into; textures are not placeable on either backend.
    // Returns an error rather than aborting, so the sg throwing façade turns a failure into a typed exception.
    [[nodiscard]] cc::result<vulkan_memory_heap_handle> create_vulkan_memory_heap(isize size_in_bytes,
                                                                                  sg::memory_heap_contents contents);

    [[nodiscard]] cc::result<sg::memory_heap_handle> try_create_memory_heap(isize size_in_bytes,
                                                                            sg::memory_heap_contents contents) override
    {
        return cc::result<sg::memory_heap_handle>(create_vulkan_memory_heap(size_in_bytes, contents));
    }

    /// Sizes and allocates a partitioned tlas for `desc`'s capacities; its first update builds it.
    [[nodiscard]] cc::result<sg::partitioned_tlas_handle> try_create_partitioned_tlas(
        sg::partitioned_tlas_description const& desc) override;
    [[nodiscard]] u64 blas_address_of(sg::blas const& blas) const override;
    [[nodiscard]] u64 buffer_address_of(sg::raw_buffer const& buffer) const override;
    /// Sizes and allocates a cluster pool for `desc`'s capacities; its first build fills it.
    [[nodiscard]] cc::result<sg::cluster_pool_handle> try_create_cluster_pool(
        sg::cluster_pool_description const& desc) override;

    [[nodiscard]] cc::result<vulkan_swapchain_handle> create_vulkan_swapchain(sg::swapchain_description const& desc);

    [[nodiscard]] cc::result<sg::swapchain_handle> try_create_swapchain(sg::swapchain_description const& desc) override
    {
        return cc::result<sg::swapchain_handle>(create_vulkan_swapchain(desc));
    }

    // The bind path and the pipelines.
    [[nodiscard]] cc::result<vulkan_binding_group_layout_handle> create_vulkan_binding_group_layout(
        cc::span<sg::binding const> bindings,
        cc::span<sg::named_sampler const> static_samplers);

    [[nodiscard]] cc::result<sg::binding_group_layout_handle> try_create_binding_group_layout(
        cc::span<sg::binding const> bindings,
        cc::span<sg::named_sampler const> static_samplers,
        sg::lifetime_scope scope) override
    {
        // Layouts are cached schemas, so a transient one is a category error rather than an unimplemented case.
        CC_ASSERT(scope == sg::lifetime_scope::persistent, "binding group layouts are persistent-only");
        return cc::result<sg::binding_group_layout_handle>(create_vulkan_binding_group_layout(bindings, static_samplers));
    }
    [[nodiscard]] cc::result<vulkan_pipeline_layout_handle> create_vulkan_pipeline_layout(
        sg::pipeline_layout_description const& desc);

    [[nodiscard]] cc::result<sg::pipeline_layout_handle> try_create_pipeline_layout(
        sg::pipeline_layout_description const& desc,
        sg::lifetime_scope scope) override
    {
        CC_ASSERT(scope == sg::lifetime_scope::persistent, "pipeline layouts are persistent-only");
        return cc::result<sg::pipeline_layout_handle>(create_vulkan_pipeline_layout(desc));
    }
    [[nodiscard]] cc::result<vulkan_compute_pipeline_handle> create_vulkan_compute_pipeline(
        sg::compute_pipeline_description const& desc);

    [[nodiscard]] cc::result<sg::compute_pipeline_handle> try_create_compute_pipeline(
        sg::compute_pipeline_description const& desc,
        sg::lifetime_scope scope) override
    {
        CC_ASSERT(scope == sg::lifetime_scope::persistent, "pipelines are persistent-only");
        return cc::result<sg::compute_pipeline_handle>(create_vulkan_compute_pipeline(desc));
    }
    [[nodiscard]] cc::result<vulkan_raster_pipeline_handle> create_vulkan_raster_pipeline(
        sg::raster_pipeline_description const& desc);

    [[nodiscard]] cc::result<sg::raster_pipeline_handle> try_create_raster_pipeline(
        sg::raster_pipeline_description const& desc,
        sg::lifetime_scope scope) override
    {
        CC_ASSERT(scope == sg::lifetime_scope::persistent, "pipelines are persistent-only");
        return cc::result<sg::raster_pipeline_handle>(create_vulkan_raster_pipeline(desc));
    }
    [[nodiscard]] cc::result<vulkan_raytracing_pipeline_handle> create_vulkan_raytracing_pipeline(
        sg::raytracing_pipeline_description const& desc);

    [[nodiscard]] cc::result<sg::raytracing_pipeline_handle> try_create_raytracing_pipeline(
        sg::raytracing_pipeline_description const& desc,
        sg::lifetime_scope scope) override
    {
        CC_ASSERT(scope == sg::lifetime_scope::persistent, "pipelines are persistent-only");
        return cc::result<sg::raytracing_pipeline_handle>(create_vulkan_raytracing_pipeline(desc));
    }
    [[nodiscard]] cc::result<vulkan_raytracing_shader_table_handle> create_vulkan_raytracing_shader_table(
        sg::raytracing_shader_table_description const& desc);

    [[nodiscard]] cc::result<sg::raytracing_shader_table_handle> try_create_raytracing_shader_table(
        sg::raytracing_shader_table_description const& desc,
        sg::lifetime_scope scope) override
    {
        CC_ASSERT(scope == sg::lifetime_scope::persistent, "shader tables are persistent-only");
        return cc::result<sg::raytracing_shader_table_handle>(create_vulkan_raytracing_shader_table(desc));
    }
    [[nodiscard]] cc::result<vulkan_binding_group_handle> create_vulkan_binding_group(
        sg::binding_group_layout_handle const& layout,
        cc::span<sg::named_view const> views,
        cc::span<sg::named_sampler const> samplers,
        sg::lifetime_scope scope);

    [[nodiscard]] cc::result<sg::binding_group_handle> try_create_binding_group(sg::binding_group_layout_handle layout,
                                                                                cc::span<sg::named_view const> views,
                                                                                cc::span<sg::named_sampler const> samplers,
                                                                                sg::lifetime_scope scope) override
    {
        return cc::result<sg::binding_group_handle>(create_vulkan_binding_group(layout, views, samplers, scope));
    }

    [[nodiscard]] cc::result<sg::binding_group_handle> try_create_binding_group(sg::binding_group_layout_handle layout,
                                                                                cc::span<sg::slotted_view const> views,
                                                                                cc::span<sg::named_sampler const> samplers,
                                                                                sg::lifetime_scope scope) override
    {
        CC_ASSERT(layout != nullptr, "binding_group requires a binding_group_layout");
        auto vk_layout = std::dynamic_pointer_cast<vulkan_binding_group_layout const>(layout);
        CC_ASSERT(vk_layout != nullptr, "binding_group_layout is not a vulkan one");
        return cc::result<sg::binding_group_handle>(
            vulkan_binding_group::create(*this, vk_layout, views, samplers, scope));
    }
    [[nodiscard]] cc::result<vulkan_staging_binding_group_handle> create_vulkan_staging_binding_group(
        sg::binding_group_layout_handle const& layout,
        int unbounded_capacity,
        sg::lifetime_scope scope);

    [[nodiscard]] cc::result<sg::staging_binding_group_handle> try_create_staging_binding_group(
        sg::binding_group_layout_handle layout,
        int unbounded_capacity,
        sg::lifetime_scope scope) override
    {
        return cc::result<sg::staging_binding_group_handle>(
            create_vulkan_staging_binding_group(layout, unbounded_capacity, scope));
    }

    sg::submission_token submit_command_list(std::unique_ptr<sg::command_list> cmd) override
    {
        return submit_vulkan_command_list(
            std::unique_ptr<vulkan_command_list>(static_cast<vulkan_command_list*>(cmd.release())));
    }

    void drop_command_list(std::unique_ptr<sg::command_list> cmd) override
    {
        drop_vulkan_command_list(std::unique_ptr<vulkan_command_list>(static_cast<vulkan_command_list*>(cmd.release())));
    }

    void async_upload_bytes_to_buffer(sg::raw_buffer_handle buffer, cc::pinned_data<byte const> data, isize offset) override
    {
        _upload_async.upload_buffer(buffer, cc::move(data), offset);
    }
    void async_upload_bytes_to_texture(sg::raw_texture_handle texture,
                                       cc::pinned_data<byte const> data,
                                       sg::subresource_index const& subresource,
                                       sg::texture_region const& region) override
    {
        _upload_async.upload_texture(texture, cc::move(data), subresource, region);
    }

    [[nodiscard]] sg::bytes_future async_download_bytes_from_buffer(sg::raw_buffer_handle buffer,
                                                                    isize offset,
                                                                    isize size_in_bytes) override
    {
        return _download_async.download_buffer(buffer, offset, size_in_bytes);
    }
    [[nodiscard]] sg::bytes_future async_download_bytes_from_texture(sg::raw_texture_handle texture,
                                                                     sg::subresource_index const& subresource,
                                                                     sg::texture_region const& region) override
    {
        return _download_async.download_texture(texture, subresource, region);
    }

    // Streaming transfers (ctx.stream), both directions and both drivers — resident payload or source, resident
    // destination or sink.
    [[nodiscard]] sg::stream_upload_handle stream_bytes_to_buffer(sg::raw_buffer_handle buffer,
                                                                  cc::pinned_data<byte const> data,
                                                                  isize offset,
                                                                  sg::stream_scope scope) override
    {
        return _upload_async.stream_buffer(buffer, cc::move(data), offset, scope);
    }
    [[nodiscard]] sg::stream_upload_handle stream_bytes_to_texture(sg::raw_texture_handle texture,
                                                                   cc::pinned_data<byte const> data,
                                                                   sg::subresource_index const& subresource,
                                                                   sg::texture_region const& region,
                                                                   sg::stream_scope) override
    {
        return _upload_async.stream_texture(texture, cc::move(data), subresource, region);
    }
    [[nodiscard]] sg::stream_upload_handle stream_source_to_buffer(sg::raw_buffer_handle buffer,
                                                                   std::unique_ptr<sg::stream_source> source,
                                                                   isize offset,
                                                                   sg::stream_scope scope) override
    {
        return _upload_async.stream_source_buffer(buffer, cc::move(source), offset, scope);
    }
    [[nodiscard]] sg::stream_upload_handle stream_source_to_texture(sg::raw_texture_handle texture,
                                                                    std::unique_ptr<sg::stream_source> source,
                                                                    sg::subresource_index const& subresource,
                                                                    sg::texture_region const& region,
                                                                    sg::stream_scope) override
    {
        return _upload_async.stream_source_texture(texture, cc::move(source), subresource, region);
    }
    [[nodiscard]] sg::stream_download_handle stream_bytes_from_buffer(sg::raw_buffer_handle buffer,
                                                                      isize offset,
                                                                      isize size_in_bytes,
                                                                      sg::stream_scope scope) override
    {
        return _download_async.stream_buffer(buffer, offset, size_in_bytes, scope);
    }
    [[nodiscard]] sg::stream_download_handle stream_bytes_from_texture(sg::raw_texture_handle texture,
                                                                       sg::subresource_index const& subresource,
                                                                       sg::texture_region const& region,
                                                                       sg::stream_scope) override
    {
        return _download_async.stream_to_sink_texture(texture, sg::stream_sink{}, subresource, region);
    }

    [[nodiscard]] sg::stream_download_handle stream_to_sink_from_buffer(sg::raw_buffer_handle buffer,
                                                                        sg::stream_sink sink,
                                                                        isize offset,
                                                                        isize size_in_bytes,
                                                                        sg::stream_scope scope) override
    {
        return _download_async.stream_to_sink_buffer(buffer, cc::move(sink), offset, size_in_bytes, scope);
    }
    [[nodiscard]] sg::stream_download_handle stream_to_sink_from_texture(sg::raw_texture_handle texture,
                                                                         sg::stream_sink sink,
                                                                         sg::subresource_index const& subresource,
                                                                         sg::texture_region const& region,
                                                                         sg::stream_scope) override
    {
        return _download_async.stream_to_sink_texture(texture, cc::move(sink), subresource, region);
    }

    // Deferred deletion: a refcount-zero GPU resource, staged for the current epoch and freed once that epoch retires.
    // Called from ~vulkan_buffer and ~vulkan_texture; safe to call from any thread.
    void schedule_deferred_deletion(vulkan_expiring_resource expiring);

    // Epoch contract — bodies in vulkan_epoch.cc.
    // Realized on a pair of timeline semaphores: the epoch timeline gates reclamation, the submission timeline answers per-list queries.

    /// `general` whichever way the transfer goes, so a texture transferred in both directions never changes layout
    /// between them.
    ///
    /// The transfer queue could copy from TRANSFER_SRC_OPTIMAL and into TRANSFER_DST_OPTIMAL, and a direction-specific
    /// layout would keep whatever compression that buys.
    /// What rules it out is the validation layer, which tracks image layouts in `vkQueueSubmit` **call** order and
    /// models no semaphore: an upload enqueued and then a download enqueued before the upload's actor has submitted
    /// puts the download's fixup, which is a direct-queue submit issued immediately, ahead of the upload's copy in
    /// call order.
    /// The layer then reads the upload's copy as naming a layout the image has left, though the semaphores order them
    /// the other way on the GPU.
    /// One layout for both directions removes the second fixup, and with it the interleave.
    ///
    /// The direction is therefore accepted and ignored, as it is on dx12.
    /// It stays in the API because it is the caller's statement of intent rather than this backend's answer, and a
    /// transfer path that submitted its own fixup in queue order could honour it.
    [[nodiscard]] sg::texture_layout async_ready_layout(sg::async_direction) const override
    {
        return sg::texture_layout::general;
    }

    [[nodiscard]] sg::texture_layout current_texture_layout(sg::raw_texture_handle const& texture,
                                                            sg::subresource_range const& range) const override
    {
        auto const t = std::dynamic_pointer_cast<vulkan_texture const>(texture);
        CC_ASSERT(t != nullptr, "texture is not a vulkan_texture");
        return t->current_layout_of(range);
    }

    [[nodiscard]] sg::epoch current_epoch() const override { return _current_epoch; }
    [[nodiscard]] sg::epoch completed_epoch() const override;
    void do_advance_epoch() override;
    // From the same descs the build records, in vulkan_raytracing.cc.
    [[nodiscard]] sg::blas_build_sizes query_blas_build_sizes(cc::span<sg::blas_triangles const> geometries,
                                                              sg::accel_build_flags flags) const override;
    [[nodiscard]] sg::blas_build_sizes query_blas_build_sizes(cc::span<sg::blas_aabbs const> geometries,
                                                              sg::accel_build_flags flags) const override;
    [[nodiscard]] sg::micromap_build_sizes query_micromap_build_sizes(sg::micromap_triangles const& triangles) const override;
    [[nodiscard]] sg::blas_build_sizes blas_sizes_of(cc::span<VkAccelerationStructureGeometryKHR const> geometries,
                                                     cc::span<u32 const> primitive_counts,
                                                     sg::accel_build_flags flags) const;
    [[nodiscard]] int in_flight_epoch_count() override;
    void retire_completed_epochs() override;
    void do_defer_until_retired(cc::unique_function<void()> fn) override;
    void block_until_submissions_complete() override;
    void block_until_transfers_drained() override;
    void wait_for_epoch(sg::epoch e) override;
    void wait_for_next_inflight_epoch() override;
    [[nodiscard]] bool are_transfers_drained() const override;
    [[nodiscard]] sg::submission_token last_issued_submission() override;
    void arm_completion_signal(u64 submission, u64 epoch) override;

    // The completion_waiter's hooks: park on the GPU timelines or a host wake, and raise that wake.
    void park_for_completion_signal(u64 submission, u64 epoch, u64 wake_generation);
    void wake_completion_signal(u64 generation);

    // The inline ring budgets.
    // Recorded here and applied at the next advance_epoch, never synchronously.
    // Re-exposed for the debug messenger, which is a free callback rather than a member.
    using sg::context::report_device_error;

    void set_inline_upload_budget(isize bytes) override { _upload_inline.set_budget(bytes); }
    void set_inline_download_budget(isize bytes) override { _download_inline.set_budget(bytes); }

    /// Whether any submitted epoch has yet to retire.
    /// The inline rings ask before blocking: with nothing in flight a full ring cannot be reclaimed by waiting, so the
    /// request falls back to a one-off allocation rather than waiting for something that is not coming.
    [[nodiscard]] bool has_epochs_in_flight();

    /// Blocks until `token`'s command list has finished executing.
    /// The readback actor uses it after it has exhausted cooperative pumping; see vulkan_download_inline.hh.
    void wait_for_submission_token(sg::submission_token token);
    [[nodiscard]] bool is_submission_complete(sg::submission_token token) const override;

    void shutdown() override;

    /// shutdown(), with every exception caught and logged.
    /// The destructor's route in: the teardown still has to run, and nothing above a destructor can act on a failure.
    void shutdown_no_throw() noexcept;

    // Index of a device memory type satisfying `type_bits` (from a requirements mask) and all of `properties`.
    // Returns UINT32_MAX if none matches.
    [[nodiscard]] u32 find_memory_type(u32 type_bits, VkMemoryPropertyFlags properties) const;

    // Index of the host-visible, host-coherent type on the largest device-local heap, or UINT32_MAX where there is none.
    // That heap is VRAM, or the memory an integrated GPU shares: a host-visible type on a smaller one is the 256 MiB
    // window of a discrete GPU without Resizable BAR, which sg::feature::rebar leaves out.
    [[nodiscard]] u32 find_rebar_memory_type() const;

    // If `r` is VK_ERROR_DEVICE_LOST, records the sticky loss reason and returns true; `what` labels the failing op.
    // Call after any VkResult on the device timeline (submit, semaphore wait), then raise sg::device_lost_exception at the public boundary.
    // See sg::context::is_device_lost for the sticky-loss surface this feeds.
    // Body in vulkan_context.cc.
    bool note_device_lost_if_lost(VkResult r, char const* what);

    [[nodiscard]] cc::result<sg::gpu_memory_usage> query_gpu_memory() const override;

    /// The staging ring behind cmd.upload; owned here because its space is reclaimed on the epoch cycle.
    vulkan_upload_inline_system _upload_inline;

    /// The transfer-queue systems behind ctx.upload / ctx.download, which are epoch-independent.
    vulkan_upload_async_system _upload_async;
    vulkan_download_async_system _download_async;

    /// The readback ring behind cmd.download, and the actor that drains it.
    vulkan_download_inline_system _download_inline;

    /// Registers a transient resource for auto-expiry at the next epoch advance, and hands it straight back.
    /// A pass-through so a creation path stays one return statement; a persistent resource passes through untouched.
    /// Bodies in vulkan_buffer.cc / vulkan_texture.cc, where the type is complete.
    [[nodiscard]] std::shared_ptr<vulkan_buffer> register_if_transient(std::shared_ptr<vulkan_buffer> buffer,
                                                                       sg::lifetime_scope scope);
    [[nodiscard]] std::shared_ptr<vulkan_texture> register_if_transient(std::shared_ptr<vulkan_texture> texture,
                                                                        sg::lifetime_scope scope);

    /// The transient resources of the open epoch, expired when it advances.
    /// Weak, so a registration never keeps a resource alive: a transient handle nobody holds is simply gone by then.
    mutable cc::mutex<cc::vector<std::weak_ptr<sg::raw_buffer const>>> _transient_expiring;
    mutable cc::mutex<cc::vector<std::weak_ptr<sg::raw_texture const>>> _transient_expiring_textures;
    // Transient TLASes built in the open epoch, expired at advance_epoch with the storage they were placed in.
    mutable cc::mutex<cc::vector<std::weak_ptr<sg::tlas const>>> _transient_expiring_tlases;

    /// Descriptors live here, and a binding group is a range of it.
    vulkan_descriptor_heap _descriptor_heap;
    vulkan_software_pool _software_pool = {*this};

    /// The objects a descriptor can only name, rather than describe inline.
    /// Both are caches for the context's life: a view or sampler an sg value type describes has no lifetime of its
    /// own, and giving each group its own objects would mean deferring their destruction behind every group.
    vulkan_image_view_cache _image_views = vulkan_image_view_cache(*this);
    vulkan_sampler_cache _samplers = vulkan_sampler_cache(*this);

    /// The descriptor-buffer entry points, loaded once at creation.
    vulkan_descriptor_functions _descriptor_functions;

    /// The ray-tracing entry points; only loaded where the device has the extensions.
    vulkan_raytracing_functions _raytracing_functions;

    /// Hands out the per-resource transfer timelines; see vulkan_completion_group.
    vulkan_completion_group_pool _group_pool;

    /// The query pools behind cmd.query.
    vulkan_query_system _query_system;

    // Set once at creation from the device's extension set; see is_raytracing_supported.
    bool _raytracing_supported = false;

    // Set once at creation where VK_EXT_opacity_micromap is enabled; see is_opacity_micromap_supported.
    cc::optional<VkPhysicalDeviceOpacityMicromapPropertiesEXT> _opacity_micromap;
    // Set once at creation where VK_NV_cluster_acceleration_structure is enabled; see is_clustered_geometry_supported.
    cc::optional<VkPhysicalDeviceClusterAccelerationStructurePropertiesNV> _clusters;

    // See is_swapchain_supported / is_headless_present_supported.
    bool _swapchain_supported = false;
    bool _headless_surface_supported = false;

    // See is_window_platform_supported; indexed by sg::window_platform.
    bool _window_platform_supported[sg::window_platform_count] = {};

    // See supports_host_query_reset.
    bool _host_query_reset = false;

    // See queue_guard.
    // Mutable so a const context can still be submitted through.
    mutable cc::mutex<int> _queue_guard;

    // See upload_queue / download_queue.
    // Owned by the device, so nothing destroys them.
    VkQueue _upload_queue = VK_NULL_HANDLE;
    VkQueue _download_queue = VK_NULL_HANDLE;
    u32 _transfer_queue_family = 0;

    // See descriptor_buffer_properties.
    VkPhysicalDeviceDescriptorBufferPropertiesEXT _descriptor_buffer_properties = {};

    // See device_properties.
    VkPhysicalDeviceProperties _device_properties = {};

    // See acceleration_structure_properties / raytracing_pipeline_properties.
    VkPhysicalDeviceAccelerationStructurePropertiesKHR _acceleration_structure_properties = {};
    VkPhysicalDeviceRayTracingPipelinePropertiesKHR _raytracing_pipeline_properties = {};

    // Where validation messages go; empty means the log.
    // See set_message_callback.
    cc::unique_function<void(vulkan_message_severity, cc::string_view)> _message_callback;

    VkInstance _instance = VK_NULL_HANDLE;
    VkPhysicalDevice _physical_device = VK_NULL_HANDLE; // owned by the instance, not destroyed
    bool _float32_filtering = false;
    bool _extended_image_formats = false;
    bool _readwrite_norm16_image_formats = false;
    bool _norm16_filtering = false;
    /// The device features of the same names, enabled wherever the device has them.
    bool _geometry_shader = false;
    bool _texture_compression_bc = false;
    bool _indirect_first_instance = false;
    bool _tessellation_shader = false;
    bool _sample_rate_shading = false;
    bool _float_specials = false;
    bool _float_denormals = false;
    bool _wireframe_fill = false;
    bool _independent_blend = false;
    bool _depth32_float_stencil8 = false;
    /// The 16-bit kinds each with the 16-bit buffer storage they need, and the whole subgroup family in compute and pixel.
    /// Creation enables the device features behind them wherever the device has them.
    bool _shader_f16 = false;
    bool _shader_int16 = false;
    bool _shader_int64 = false;
    bool _shader_f64 = false;
    bool _shader_int64_atomics = false;
    bool _shader_shared_int64_atomics = false;
    /// `descriptorBindingVariableDescriptorCount`, enabled wherever the device has it.
    bool _unbounded_binding_arrays = false;
    bool _subgroups = false;
    bool _vertex_layer_output = false;
    /// `drawIndirectCount` and `multiDrawIndirect` both, enabled wherever the device has them.
    bool _indirect_draw_count = false;
    /// `multiview`, enabled wherever the device has it.
    bool _view_instancing = false;
    /// `vertexPipelineStoresAndAtomics`, enabled wherever the device has it.
    bool _vertex_pipeline_stores = false;
    bool _clip_distances = false; // shaderClipDistance, enabled where the device has it
    /// `VK_EXT_shader_atomic_float`, enabled with its buffer and shared float32 atomics and adds alike.
    bool _float_atomic_add = false;
    /// `VK_KHR_shader_quad_control` with `VK_KHR_shader_maximal_reconvergence`, both enabled.
    bool _quad_control = false;
    /// `multiViewport` with `shaderOutputViewportIndex`, both enabled.
    bool _multi_viewport = false;
    /// `VK_EXT_ray_tracing_invocation_reorder`, enabled where the device reorders rather than only accepting the calls.
    bool _shader_execution_reordering = false;
    /// `VK_NV_partitioned_acceleration_structure`, enabled with its entry points loaded.
    bool _partitioned_tlas = false;
    bool _native_spirv = false;
    sg::native_debug_info _native_debug_info
        = sg::native_debug_info::none; // vulkan_config::native_debug_info, or the environment
    /// `VK_EXT_mesh_shader`'s mesh and task stages, enabled wherever the device has both, and its draw.
    bool _mesh_shader = false;
    PFN_vkCmdDrawMeshTasksEXT _cmd_draw_mesh_tasks = nullptr;
    /// VK_KHR_pipeline_executable_properties, where `vulkan_config::capture_driver_statistics` asked and the device has it.
    PFN_vkGetPipelineExecutablePropertiesKHR _get_pipeline_executable_properties = nullptr;
    PFN_vkGetPipelineExecutableStatisticsKHR _get_pipeline_executable_statistics = nullptr;
    [[nodiscard]] bool captures_driver_statistics() const { return _get_pipeline_executable_statistics != nullptr; }
    /// Where `vulkan_config::capture_driver_representations` asked too.
    PFN_vkGetPipelineExecutableInternalRepresentationsKHR _get_pipeline_executable_representations = nullptr;
    [[nodiscard]] bool captures_driver_representations() const
    {
        return _get_pipeline_executable_representations != nullptr;
    }
    PFN_vkCmdDrawMeshTasksIndirectEXT _cmd_draw_mesh_tasks_indirect = nullptr;

    /// `VK_EXT_debug_utils`' naming and labeling, loaded wherever the loader has the extension; each is null otherwise.
    struct debug_utils_functions
    {
        PFN_vkSetDebugUtilsObjectNameEXT set_object_name = nullptr;
        PFN_vkCmdBeginDebugUtilsLabelEXT begin_label = nullptr;
        PFN_vkCmdEndDebugUtilsLabelEXT end_label = nullptr;
        PFN_vkCmdInsertDebugUtilsLabelEXT insert_label = nullptr;
    };
    debug_utils_functions _debug_utils;

    /// Names the object `handle` of `type` for a capture tool and the validation layer; nothing without debug utils.
    void set_debug_name(VkObjectType type, u64 handle, cc::string_view name) const;
    /// What a pipeline may require of its subgroups' size: all zero where `subgroupSizeControl` was not enabled.
    struct subgroup_size_control
    {
        u32 min_size = 0;
        u32 max_size = 0;
        /// A workgroup of a required size holds at most this many subgroups.
        u32 max_workgroup_subgroups = 0;
        VkShaderStageFlags stages = 0;
    };
    subgroup_size_control _subgroup_size_control;
    /// Without it every sampler is created with anisotropy off; with it, maxAnisotropy is clamped to the device limit.
    bool _sampler_anisotropy = false;
    bool _correct_anisotropic_lod = true;

    // The device's memory types, read once at construction: they never change, and a staging ring allocates far too
    // often to re-query them per allocation.
    VkPhysicalDeviceMemoryProperties _memory_properties = {};
    u32 _rebar_memory_type = UINT32_MAX; // find_rebar_memory_type, at construction
    VkDevice _device = VK_NULL_HANDLE;
    VkQueue _queue = VK_NULL_HANDLE; // owned by the device, not destroyed
    u32 _queue_family_index = 0;

    // The epoch timeline is signaled with the epoch value at the end of each epoch.
    // The submission timeline carries a per-command-list value on the same queue.
    // Both are VK_SEMAPHORE_TYPE_TIMELINE, so completion is a counter read rather than a host event.
    VkSemaphore _epoch_timeline = VK_NULL_HANDLE;
    VkSemaphore _submission_timeline = VK_NULL_HANDLE;

    // Raised from the host to wake the completion signal waiter, which parks on it beside the two above.
    // Vulkan has no host event for a timeline, so a third timeline is how a wait on one gets interrupted.
    VkSemaphore _completion_wake_timeline = VK_NULL_HANDLE;
    // Parks a thread (or a pump) on the timelines above for the completion asyncs.
    // Created on the first arm, stopped in shutdown.
    std::unique_ptr<sg::impl::completion_waiter> _completion_waiter;

    // The BVH builder's warm-up (sg::builder_warmup), body in vulkan_builder_warmup.cc.
    // Started by whichever thread first asks for hardware ray tracing, and joined before shutdown.
    sg::impl::builder_warmup_thread _builder_warmup;
    void warm_up_builder();
    void record_throwaway_build() const;

    sg::execution_model _execution = sg::execution_model::may_block;

    // Written only by advance (externally synchronized), read concurrently by create/submit/drop.
    sg::epoch _current_epoch = sg::epoch::first;

    // create / submit / drop are thread-safe, so the shared bookkeeping they touch is synchronized:
    //  - _open_command_lists: bumped per create, dropped per submit/drop — a lock-free counter.
    //  - _next_submission: the next completion token, guarded together with the vkQueueSubmit + signal so token order == queue/signal order.
    //  - _command_pools: the command-pool pool (see vulkan_command_pool_set).
    std::atomic<int> _open_command_lists = 0; // must reach 0 before advance — lists cannot span epochs
    // cc::mutex's value ctor is explicit, so the type is named rather than left to `= {…}`.
    cc::mutex<sg::submission_token> _next_submission = cc::mutex<sg::submission_token>(sg::submission_token::first);

    /// The epoch of the last list submitted, read and written only under `_next_submission`.
    /// The first list of a newer epoch carries the barrier that makes the epoch boundary one (see submit_command_list).
    sg::epoch _last_submitted_epoch = sg::epoch::first;
    cc::mutex<vulkan_command_pool_set> _command_pools;

    // Hands each open command list a dense access-tracking slot, acquired at create and released at submit/drop.
    // Internally synchronized.
    sg::command_list_slot_allocator _command_list_slots;

    cc::mutex<vulkan_epoch_state> _epoch_state;

    VkDebugUtilsMessengerEXT _debug_messenger = VK_NULL_HANDLE; // VK_NULL_HANDLE when validation is off
};

namespace sg
{
/// Creates a context on the Vulkan backend.
/// Returns an error (never asserts) on environment failure: no driver, no device with a graphics queue, no timeline-semaphore support, a refused device or semaphore.
/// Lives in `sg` rather than sg::backend::vulkan so every backend shares the create_*_context prefix; sg itself neither depends on nor knows this backend.
[[nodiscard]] cc::result<context_handle> create_vulkan_context(backend::vulkan::vulkan_config const& config = {});

/// Every physical device with a graphics queue, in the loader's order, described as a context on it would describe it.
/// Pass one's `luid` to `vulkan_config::adapter_luid` to create a context on it.
/// Creates a throwaway instance and no device; empty where there is no Vulkan loader or driver.
[[nodiscard]] cc::vector<adapter_info> enumerate_vulkan_adapters();
} // namespace sg

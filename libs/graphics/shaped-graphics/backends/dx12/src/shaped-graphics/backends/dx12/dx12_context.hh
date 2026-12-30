#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/thread_pump.hh>
#include <shaped-graphics/backends/dx12/dx12_buffer.hh>
#include <shaped-graphics/backends/dx12/dx12_command_allocator_pool.hh>
#include <shaped-graphics/backends/dx12/dx12_command_list.hh>
#include <shaped-graphics/backends/dx12/dx12_common.hh>
#include <shaped-graphics/backends/dx12/dx12_completion_group.hh>
#include <shaped-graphics/backends/dx12/dx12_cpu_descriptor_heap.hh>
#include <shaped-graphics/backends/dx12/dx12_descriptor_heap.hh>
#include <shaped-graphics/backends/dx12/dx12_download_async.hh>
#include <shaped-graphics/backends/dx12/dx12_download_inline.hh>
#include <shaped-graphics/backends/dx12/dx12_dred.hh> // note_device_removed_if_lost appends dred_report
#include <shaped-graphics/backends/dx12/dx12_epoch.hh>
#include <shaped-graphics/backends/dx12/dx12_memory_heap.hh>
#include <shaped-graphics/backends/dx12/dx12_placed_pool.hh>
#include <shaped-graphics/backends/dx12/dx12_query.hh>
#include <shaped-graphics/backends/dx12/dx12_sampler.hh>
#include <shaped-graphics/backends/dx12/dx12_software_pool.hh>
#include <shaped-graphics/backends/dx12/dx12_swapchain.hh>
#include <shaped-graphics/backends/dx12/dx12_texture.hh>
#include <shaped-graphics/backends/dx12/dx12_upload_async.hh>
#include <shaped-graphics/backends/dx12/dx12_upload_inline.hh>
#include <shaped-graphics/backends/dx12/fwd.hh>
#include <shaped-graphics/barrier/command_list_slot.hh>
#include <shaped-graphics/binding/compiled_shader.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/context/impl/builder_warmup.hh>
#include <shaped-graphics/context/impl/completion_waiter.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/memory/allocation_info.hh>

#include <atomic>

/// How bad one D3D12 debug-layer message is, mirroring D3D12_MESSAGE_SEVERITY so a listener needs no d3d12sdklayers.h.
/// Ordered worst-first, so `severity <= dx12_message_severity::warning` is "something is wrong".
enum class sg::backend::dx12::dx12_message_severity : sg::u8
{
    corruption,
    error,
    warning,
    info,
    message,
};

/// Which adapter a dx12 context is created on.
///
/// The `SC_DX12_ADAPTER` environment variable overrides the host for a whole process, which is how a developer reproduces a GPU-less CI run on a machine that has a GPU.
/// `warp` hides every hardware adapter: `hardware` then errors, `hardware_or_warp` takes WARP, and `has_hardware_adapter()` answers false.
/// `hardware` hides WARP the same way: `warp` then errors, and `hardware_or_warp` takes a hardware GPU or errors.
/// That is how a CI job without a GPU keeps its WARP drivers from running, since they skip when WARP is missing.
/// `none` hides both, which is that CI job reproduced on a machine that has a GPU.
/// Any other value is ignored with a warning.
enum class sg::backend::dx12::dx12_adapter : sg::u8
{
    /// A hardware GPU, and an error where the host has none.
    /// No adapter of Microsoft's vendor id counts, even one DXGI does not flag as software: that is WARP.
    hardware,

    /// The WARP software adapter, present on every Windows host, which is what makes a headless run possible.
    warp,

    /// A hardware GPU where there is one, WARP where there is not.
    hardware_or_warp,
};

/// Creation config for the dx12 context.
/// The flags are independent.
struct sg::backend::dx12::dx12_config
{
    /// Ask for the D3D12 debug/validation layer, which is a PROCESS-WIDE switch and not a per-context one.
    ///
    /// `true` activates it for the whole process, if it is not active already.
    /// `false` means only that THIS context does not ask for it, and never that this context runs unvalidated:
    /// once anything has activated the layer, every context created afterwards is validated too.
    ///
    /// **There is no way to deactivate it, and none is offered.**
    /// D3D12 makes the switch one-way, and a context that asked for validation is still relying on it -- so a later
    /// `false` must not, and does not, take it away.
    /// That asymmetry is why this is named for activating rather than for enabling.
    ///
    /// There is no per-device alternative to reach for either.
    /// ID3D12DebugDevice is obtained FROM a device that already carries the layer and only tunes it; a device created
    /// without the layer cannot be given one afterwards.
    ///
    /// **It must be activated before this process creates its first device.**
    /// Activating it later is undefined per the D3D12 contract, and on at least one NVIDIA driver it RESETS the
    /// adapter: D3D12CreateDevice on it then fails with DXGI_ERROR_DEVICE_RESET for seconds while the GPU is healthy.
    /// So create_dx12_context REFUSES a late activation instead of performing it, and the caller asks on the first
    /// context the process creates.
    /// dx12-debug-layer-order-manual-test.cc demonstrates the reset in raw D3D12.
    ///
    /// Best-effort: skipped when the layer isn't installed.
    bool activate_global_debug_layer = false;

    /// SGL shaders are DXIL that SGL writes itself, and an entry point it has no lowering for yet goes through DXC.
    /// `false` takes the text route, SGL's HLSL through DXC, for every SGL shader of this context.
    bool native_dxil = true;

    /// What SGL's own DXIL carries of the source, in a debug module beside the program, for PIX and RenderDoc (EMIT-257).
    /// The program part keeps its bytes, and what DXC compiles is untouched; `SC_SG_NATIVE_DEBUG_INFO` overrides it.
    sg::native_debug_info native_debug_info = sg::native_debug_info::none;

    /// Enable DRED, so a device removal reports what the GPU was doing rather than only an HRESULT.
    ///
    /// Auto-breadcrumbs cost a write per command-list operation, which is why this is off by default and worth
    /// turning on where a removal is what you are chasing.
    /// Independent of the debug layer: DRED is the runtime's own bookkeeping and needs no Graphics Tools.
    /// See libs/graphics/shaped-graphics/backends/dx12/src/shaped-graphics/backends/dx12/dx12_dred.hh.
    bool enable_dred = false;

    /// The adapter the device is created on.
    dx12_adapter adapter = dx12_adapter::hardware;

    /// The adapter with this LUID, in place of `adapter`: what an XR runtime names, or another context's `sg::adapter_info::luid`.
    /// Creation fails where no adapter has it, rather than falling back to another, and where `SC_DX12_ADAPTER` hides the one that does.
    cc::optional<u64> adapter_luid;

    /// The least feature level the device is created at, for a runtime that demands more than sg's own floor of 11_0.
    D3D_FEATURE_LEVEL minimum_feature_level = D3D_FEATURE_LEVEL_11_0;

    /// What `execution()` reports: `may_block` for a real renderer, `never_block` to run this context under a browser's rules on the dev box.
    ///
    /// Test-only in intent.
    /// It changes nothing about how the backend waits internally.
    /// It makes sg's own internal waits assert, which is how the suite proves sg and its callers get by awaiting.
    /// The inline rings' back-pressure still parks when a ring is full; issue: feat-sg-never-block-backend-waits lists those waits.
    sg::execution_model execution = sg::execution_model::may_block;

    /// Whether this context reports no ray tracing whatever the device has: neither `ray_query` nor `raytracing_pipeline`, and `cmd.raytracing.is_supported()` false.
    ///
    /// Test-only in intent, like `execution`.
    /// It is how a suite proves that a caller draws on a device without ray tracing, on a host whose device has it.
    /// Building an acceleration structure then breaks its precondition, exactly as it would on an adapter without DXR.
    bool withhold_raytracing = false;

    /// Whether this context reports no `binding_arrays` whatever the device has, as WebGPU's core does.
    ///
    /// Test-only in intent, like `withhold_raytracing`.
    /// It is how a suite runs a caller's non-bindless path, sv's bound raster mode above all, natively on a host whose device has them.
    /// Only the report changes: a layout with an array binding still builds, so it is the caller's to honor it.
    bool withhold_binding_arrays = false;

    /// Whether this context reports no `primitive_index`, as the webgpu backend always does.
    ///
    /// Test-only in intent, like `withhold_binding_arrays`: it is how sv's pulled bound draws run natively.
    bool withhold_primitive_index = false;

    /// Whether the first use of hardware ray tracing compiles the driver's BVH builder on a thread of its own; see sg::builder_warmup.
    /// The context joins that thread before it shuts down, so a short process that asked for ray tracing waits for the compile there.
    sg::builder_warmup builder_warmup = sg::builder_warmup::automatic;

    /// Capacity of the inline UPLOAD ring buffer, in bytes.
    /// Bounds the per-epoch inline upload volume.
    isize upload_ring_bytes = sg::context_upload_scope::default_inline_budget_bytes;

    /// Capacity of the inline READBACK ring buffer, in bytes.
    /// Bounds the in-flight inline download volume.
    isize download_ring_bytes = isize(16) * 1024 * 1024;

    /// Size of one async-upload staging window, in bytes.
    /// The staging buffer is triple-buffered — three of these — so CPU memcpy and GPU copy overlap.
    /// An upload larger than a window packs across successive windows.
    /// Bigger windows amortize submits; smaller ones cut latency and memory.
    isize async_upload_window_bytes = isize(16) * 1024 * 1024;

    /// Size of one async-download (readback) staging window, in bytes.
    /// Triple-buffered like the upload window; a read larger than a window packs across successive windows.
    /// Bigger windows amortize submits; smaller ones cut latency and memory.
    isize async_download_window_bytes = isize(16) * 1024 * 1024;

    /// Total descriptors in the shader-visible CBV/SRV/UAV heap binding_groups allocate their tables from.
    /// A bindless group takes its whole table per snapshot, so this must hold several of the largest one; D3D12 allows 1,000,000.
    int descriptor_heap_capacity = 1 << 18;

    /// Share (0..1) of the descriptor heap reserved for the per-epoch-reclaimed transient ring; the rest is the persistent bump region.
    float descriptor_transient_fraction = 0.25f;

    /// Total descriptors in the shader-visible SAMPLER heap dynamic samplers are written into.
    /// D3D12 caps a shader-visible sampler heap at 2048.
    /// Split into transient/persistent by descriptor_transient_fraction.
    int sampler_heap_capacity = 512;

    /// Descriptors in the non-shader-visible RTV / DSV heaps render-target / depth-stencil views are created into.
    /// An open command list holds as many RTVs as the most color targets one of its scopes bound, and one DSV.
    /// So these bound how many command lists that render can be open at once — 32 lists of eight targets at the default.
    int rtv_heap_capacity = 256;
    int dsv_heap_capacity = 256;
    int uav_clear_heap_capacity = 256; ///< one slot per command list that fills or clears
};

/// DirectX 12 implementation of sg::context.
/// The sg::context virtuals are thin forwarders to the backend-typed create_dx12_* methods — prefer those when you hold a dx12_context.
class sg::backend::dx12::dx12_context final : public sg::context
{
    // dx12 consumes DXIL only.
    static constexpr sg::shader_format k_accepted_shader_formats[] = {sg::shader_format::dxil};

public:
    // Default-constructs an empty context; create_dx12_context populates the device objects and initializes the inline transfer systems.
    // The COM pointers and fences start null.
    dx12_context()
      : sg::context(sg::backend_kind::dx12, sg::thread_model::multi_threaded, k_accepted_shader_formats),
        _cmd_pool(*this),
        _upload_inline(*this),
        _download_inline(*this),
        _upload_async(*this),
        _download_async(*this),
        _query_system(*this)
    {
        _counts_committed_memory = true;
    }

    // Runs shutdown() before the base dtor asserts it, under the device lifecycle lock until the members are gone too.
    ~dx12_context() override
    {
        // before the lock: the warm-up holds it shared while it records
        _builder_warmup.join();
        hold_device_lifecycle_until_destroyed();
        shutdown();
    }

    /// Whether this device supports ray tracing (DXR tier >= 1.0), cached from CheckFeatureSupport at creation.
    /// That is the pipeline and acceleration structures, so a build_blas / build_tlas requires it.
    /// Surfaced through cmd.raytracing.is_supported().
    [[nodiscard]] sg::impl::software_acceleration_pool* software_pool() override { return &_software_pool; }

    [[nodiscard]] sg::feature_implementation implementation_of_supported(sg::feature f) const override
    {
        return f == sg::feature::ray_tracing_motion_blur ? sg::feature_implementation::emulated
                                                         : sg::feature_implementation::native;
    }

    [[nodiscard]] bool supports_raytracing() const { return _raytracing_tier >= D3D12_RAYTRACING_TIER_1_0; }

    /// Whether this context has started its BVH builder's warm-up (sg::builder_warmup); it never stops being true.
    [[nodiscard]] bool builder_warmup_started() const { return _builder_warmup.is_started(); }

    /// Whether this device supports inline `RayQuery` (DXR tier >= 1.1).
    [[nodiscard]] bool supports_ray_query() const { return _raytracing_tier >= D3D12_RAYTRACING_TIER_1_1; }

    /// Whether this device builds clustered geometry and partitioned TLAS through `ExecuteIndirectRTASOperations`.
    /// Only the preview Agility SDK, with its experimental features enabled, ever answers true.
    /// `sg::feature::partitioned_tlas` reports it; clusters wait for libs/graphics/shaped-graphics/docs/plans/clusters-and-partitioned-tlas.md.
    [[nodiscard]] bool supports_clusters_and_ptlas() const { return _clusters_and_ptlas; }

    /// Sizes and allocates a partitioned tlas through the preview runtime; refused on any other.
    [[nodiscard]] cc::result<sg::partitioned_tlas_handle> try_create_partitioned_tlas(
        sg::partitioned_tlas_description const& desc) override;
    [[nodiscard]] u64 blas_address_of(sg::blas const& blas) const override;
    [[nodiscard]] u64 buffer_address_of(sg::raw_buffer const& buffer) const override;
    /// Sizes and allocates a cluster pool through the preview runtime; refused on any other.
    [[nodiscard]] cc::result<sg::cluster_pool_handle> try_create_cluster_pool(
        sg::cluster_pool_description const& desc) override;

    [[nodiscard]] sg::execution_model execution() const override { return _execution; }
    [[nodiscard]] bool prefers_native_dxil() const override { return _native_dxil; }
    [[nodiscard]] bool draws_mesh_polyfill() const override { return true; }
    [[nodiscard]] sg::native_debug_info native_debug_info() const override { return _native_debug_info; }

    /// D3D12 has every stage sg models, and headless present is always available here.
    ///
    /// Headless is a fact about the emulation rather than about the device: DXGI needs a real presentation target, so a
    /// headless chain is `buffer_count` ordinary render-target textures and a present that signals the fence and
    /// rotates the index — nothing in that asks the device for anything.
    [[nodiscard]] bool supports(sg::feature f) const override
    {
        switch (f)
        {
        case sg::feature::ray_query:
            return supports_ray_query();
        case sg::feature::raytracing_pipeline:
            return supports_raytracing();
        case sg::feature::timestamp_query:
            return _query_system.supports_timestamps();
        case sg::feature::binding_arrays:
            return !_withhold_binding_arrays;
        case sg::feature::primitive_index:
            return !_withhold_primitive_index;
        case sg::feature::headless_present:
        case sg::feature::geometry_shader:
        case sg::feature::tessellation_shader:
        case sg::feature::readwrite_image_formats:
        case sg::feature::float32_filtering:
        case sg::feature::multisampled_array_textures:
        case sg::feature::sample_rate_shading:
        case sg::feature::wireframe_fill:
        case sg::feature::independent_blend: // each render target's blend is its own in D3D12_BLEND_DESC
        case sg::feature::depth32_float_stencil8:
        case sg::feature::device_coherence:        // `globallycoherent` is core HLSL
        case sg::feature::image_atomics:           // typed UAV atomics on r32 integer formats are required
        case sg::feature::texture_compression_bc:  // BC1-BC7 are required at feature level 11_0
        case sg::feature::first_instance:          // SV_StartInstanceLocation, of the shader model 6.8 SGL emits
        case sg::feature::indirect_first_instance: // StartInstanceLocation is a plain field of the indirect arguments
        case sg::feature::indirect_draw_count:     // ExecuteIndirect's count buffer
        // `IsHelperLane()` needs SM 6.6 and SGL compiles at SM 6.8; `InterlockedCompareExchange` is strong, so no loop asks it
        case sg::feature::helper_lane_query:
            return true;
        case sg::feature::extended_image_formats:
            return _extended_image_formats;
        case sg::feature::readwrite_norm16_image_formats:
            return _readwrite_norm16_image_formats;
        case sg::feature::norm16_filtering:
            return _norm16_filtering;
        case sg::feature::opacity_micromap: // DXR 1.2, which only the Agility SDK carries
            return _opacity_micromap;
        case sg::feature::unaligned_block_compression:
            return _unaligned_block_textures;
        case sg::feature::shader_f16:
        case sg::feature::shader_int16:
            return _native_16bit_shader_ops;
        case sg::feature::subgroups:
        case sg::feature::quad_control:
            return _wave_ops;
        // every D3D12 device has 16 viewports, and SV_ViewportArrayIndex from a vertex stage beside the layer
        case sg::feature::multi_viewport:
            return _vertex_layer_output;
        case sg::feature::shader_int64:
            return _int64_shader_ops;
        case sg::feature::shader_f64:
            return _double_shader_ops;
        case sg::feature::shader_int64_atomics:
        case sg::feature::shader_int64_min_max_atomics:
            return _int64_atomics;
        case sg::feature::shader_shared_int64_atomics:
            return _shared_int64_atomics;
        case sg::feature::unbounded_binding_arrays:
            return _unbounded_binding_arrays;
        case sg::feature::vertex_layer_output:
            return _vertex_layer_output;
        case sg::feature::shader_execution_reordering:
            return _shader_execution_reordering;
        case sg::feature::float_specials:
            // DXIL keeps them on every device once DXC compiles with -Gis
            return true;
        case sg::feature::float_denormals:
            // -denorm preserve, from Shader Model 6.2, which every shader of this backend compiles at or above
            return true;
        case sg::feature::view_instancing:
            return _view_instancing;
        case sg::feature::pixel_view_read_workaround:
            // docs/bugs-external/intel-d3d12-view-instancing-draws-nothing
            return _view_instancing && metrics.adapter().vendor_id == 0x8086 && !metrics.adapter().is_software;
        case sg::feature::mesh_shader:
            return _mesh_shader;
        case sg::feature::ray_tracing_motion_blur:
            // DXR has no motion, so a package's SOFTWARE_TRACE walks it in software
            return supports_ray_query();
        case sg::feature::vertex_pipeline_stores:
            // a UAV is visible to every stage of a root signature
            return true;
        case sg::feature::early_depth_test:
            // `[earlydepthstencil]` is Shader Model 5's
            return true;
        case sg::feature::clip_distances:
            // `SV_ClipDistance` is every feature level's
            return true;
        case sg::feature::float_atomic_add:
            // HLSL's float atomics are bitwise exchanges alone; an add is NVAPI's, which this backend does not take
            return false;
        case sg::feature::partitioned_tlas:
            // the preview runtime's, which reports it for clusters and partitioned tlas together
            return _clusters_and_ptlas;
        case sg::feature::clustered_geometry:
            // the preview runtime's, reported with the partitioned tlas under one cap
            return _clusters_and_ptlas;
        case sg::feature::gpu_written_tlas:
            // a TLAS build reads its D3D12_RAYTRACING_INSTANCE_DESCs from a buffer, whoever wrote them
            return supports_raytracing();
        case sg::feature::rebar:
            return _gpu_upload_heap;
        case sg::feature::nonuniform_atomic_workaround:
            // docs/bugs-external/nonuniform-indexed-atomics-count-other-lanes
            return !_withhold_binding_arrays && !metrics.adapter().is_software
                && (metrics.adapter().vendor_id == 0x8086 || metrics.adapter().vendor_id == 0x1002);
        case sg::feature::ray_query_load_workaround:
            // docs/bugs-external/amd-d3d12-branching-nonuniform-loads-after-ray-query-hang
            return !metrics.adapter().is_software && metrics.adapter().vendor_id == 0x1002;
        case sg::feature::nonuniform_length_workaround:
        case sg::feature::float3_table_workaround:
            // a vulkan driver's alone
            return false;
        case sg::feature::float_round_trip_workaround:
            // Intel's dx12 folds the cast pair too, but SGL's dx12 routes have no spelling of it yet:
            // bug-sg-diff-half-corpus-fails-on-intel
            return false;
        }
        return false;
    }

    /// Routes this device's debug-layer messages to `callback` instead of the log.
    /// D3D12 delivers a message to every context on the device that raised it, and two contexts on one adapter share a device, so a listener sees messages its sibling contexts raised too.
    /// Without listeners a message is logged once per device, by the oldest context on it that has none.
    /// Only ever called while the debug layer is active in this process, and only for messages raised after creation returned.
    /// The runtime raises a message on whatever thread provoked it, and this setter is not synchronized against that — set it before the context is driven from a second thread.
    /// Passing an empty function restores the stderr default.
    void set_message_callback(cc::unique_function<void(dx12_message_severity, cc::string_view)> callback)
    {
        _message_callback = cc::move(callback);
    }

    // backend-typed API — prefer these when you already hold a dx12_context

    [[nodiscard]] cc::result<std::unique_ptr<dx12_command_list>> create_dx12_command_list();
    /// `is_marked` is buffer_resource_desc's: storage a refit will read and write is marked as a structure.
    /// `heap_type` is a dedicated buffer's alone; a placed one lives in its heap's.
    [[nodiscard]] cc::result<dx12_buffer_handle> create_dx12_buffer(isize size_in_bytes,
                                                                    sg::buffer_usages usage,
                                                                    sg::allocation_info const& alloc,
                                                                    bool is_marked = false,
                                                                    D3D12_HEAP_TYPE heap_type = D3D12_HEAP_TYPE_DEFAULT);

    /// A committed buffer in a GPU upload heap, mapped for its whole life; only where `_gpu_upload_heap` holds.
    [[nodiscard]] cc::result<sg::rebar_allocation> create_dx12_rebar_buffer(isize size_in_bytes, sg::buffer_usages usage);
    /// Persistent acceleration-structure storage created marked, as `ctx.persistent.create_raw_buffer` would otherwise.
    [[nodiscard]] sg::raw_buffer_handle create_marked_structure_storage(isize size_in_bytes,
                                                                        sg::allocation_info const& alloc);
    [[nodiscard]] cc::result<dx12_texture_handle> create_dx12_texture(sg::texture_description const& desc,
                                                                      sg::allocation_info const& alloc);

    /// An sg texture over a resource someone else created.
    ///
    /// **The resource must be in COMMON whenever a list using it is submitted, and sg leaves it there.**
    /// sg barriers with enhanced barriers, which D3D12 lets meet a legacy resource state only at COMMON; a resource
    /// handed out in any other state — an OpenXR D3D12 swapchain image, in RENDER_TARGET — is refused by the debug
    /// layer at the first submit.
    /// Such a resource is filled from a native scope with legacy barriers of its own instead.
    ///
    /// The texture holds a reference and never destroys the resource, so the owner's own release is what ends it.
    /// Its views are made in `desc.format`, which must be one the resource's format admits, a typeless one included.
    /// Errors where the resource's shape is not `desc`'s, or it lacks a flag `desc.usage` needs.
    [[nodiscard]] cc::result<dx12_texture_handle> wrap_dx12_texture(ID3D12Resource* resource,
                                                                    sg::texture_description const& desc);
    [[nodiscard]] cc::result<dx12_memory_heap_handle> create_dx12_memory_heap(isize size_in_bytes,
                                                                              sg::memory_heap_contents contents);
    [[nodiscard]] cc::result<dx12_swapchain_handle> create_dx12_swapchain(sg::swapchain_description const& desc);
    sg::submission_token submit_dx12_command_list(std::unique_ptr<dx12_command_list> cmd);
    void drop_dx12_command_list(std::unique_ptr<dx12_command_list> cmd);

    // The drop cleanup on an unsubmitted list: reclaim its allocator/list/slot, discard its recorded downloads, drop the open-list count.
    // Shared by drop_dx12_command_list and the list's destructor auto-drop.
    // Do not call it directly — go through drop_dx12_command_list.
    void reclaim_unsubmitted_command_list(dx12_command_list& cmd);

    // Bind path — backend-typed creates, so no downcasts when you hold a dx12_context; bodies in dx12_bind.cc.
    // `scope` must be persistent: transient bind-path resources are not implemented yet.
    [[nodiscard]] cc::result<dx12_binding_group_layout_handle> create_dx12_binding_group_layout(
        cc::span<sg::binding const> bindings,
        cc::span<sg::named_sampler const> static_samplers,
        sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_pipeline_layout_handle> create_dx12_pipeline_layout(
        sg::pipeline_layout_description const& desc,
        sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_compute_pipeline_handle> create_dx12_compute_pipeline(
        sg::compiled_shader const& shader,
        dx12_pipeline_layout_handle layout,
        cc::span<byte const> cached_pipeline,
        sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_raster_pipeline_handle> create_dx12_raster_pipeline(
        sg::raster_pipeline_description const& desc,
        dx12_pipeline_layout_handle layout,
        sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_raytracing_pipeline_handle> create_dx12_raytracing_pipeline(
        sg::raytracing_pipeline_description const& desc,
        dx12_pipeline_layout_handle layout,
        sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_raytracing_shader_table_handle> create_dx12_raytracing_shader_table(
        sg::raytracing_shader_table_description const& desc,
        sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_binding_group_handle> create_dx12_binding_group(dx12_binding_group_layout_handle layout,
                                                                                  cc::span<sg::named_view const> views,
                                                                                  cc::span<sg::named_sampler const> samplers,
                                                                                  sg::lifetime_scope scope);
    [[nodiscard]] cc::result<dx12_staging_binding_group_handle> create_dx12_staging_binding_group(
        dx12_binding_group_layout_handle layout,
        int unbounded_capacity,
        sg::lifetime_scope scope);

    // Render-target / depth-stencil descriptors.
    // RTV/DSV are CPU-only — bound via the output-merger, not a descriptor table — so they get their own non-shader-visible heaps rather than a binding group.
    // Each create allocates a heap slot and writes the descriptor; free the returned slot when the view is done with.
    // Returns an error when the RTV/DSV heap is exhausted; bodies in dx12_bind.cc.
    [[nodiscard]] cc::result<dx12_descriptor_ref> create_dx12_render_target_view(sg::render_target_view const& view);
    [[nodiscard]] cc::result<dx12_descriptor_ref> create_dx12_depth_stencil_view(sg::depth_stencil_view const& view);
    void free_dx12_render_target_view(cpu_descriptor_slot slot) { _rtv_heap->free(slot); }
    void free_dx12_depth_stencil_view(cpu_descriptor_slot slot) { _dsv_heap->free(slot); }
    void free_dx12_uav_clear_view(cpu_descriptor_slot slot) { _uav_clear_heap->free(slot); }

    /// Stages a refcount-zero GPU resource for deferred deletion, attributed to the epoch it dies in and freed once that epoch retires.
    /// Called from ~dx12_buffer; safe to call from any thread.
    void schedule_deferred_deletion(dx12_expiring_resource expiring);

    // sg::context overrides — forward to the backend-typed methods above.
    // A command list is only ever a dx12 one here, since backends never mix, so the downcast is sound.
    // A CC_ASSERT'd dynamic_cast guards against a foreign command list slipping in, compiled out in release.

    [[nodiscard]] cc::result<std::unique_ptr<sg::command_list>> try_create_command_list() override
    {
        return note_device_loss_on_error(cc::result<std::unique_ptr<sg::command_list>>(create_dx12_command_list()),
                                         "create_command_list");
    }

    [[nodiscard]] cc::result<sg::raw_buffer_handle> try_create_raw_buffer(isize size_in_bytes,
                                                                          sg::buffer_usages usage,
                                                                          sg::allocation_info const& alloc) override
    {
        return note_device_loss_on_error(
            cc::result<sg::raw_buffer_handle>(create_dx12_buffer(size_in_bytes, usage, alloc)), "create_raw_buffer");
    }

    [[nodiscard]] cc::result<sg::rebar_allocation> try_create_rebar_buffer(isize size_in_bytes,
                                                                           sg::buffer_usages usage) override
    {
        return note_device_loss_on_error(create_dx12_rebar_buffer(size_in_bytes, usage), "create_rebar_buffer");
    }

    [[nodiscard]] cc::result<sg::raw_texture_handle> try_create_raw_texture(sg::texture_description const& desc,
                                                                            sg::allocation_info const& alloc) override
    {
        return note_device_loss_on_error(cc::result<sg::raw_texture_handle>(create_dx12_texture(desc, alloc)),
                                         "create_raw_texture");
    }

    [[nodiscard]] cc::result<sg::memory_heap_handle> try_create_memory_heap(isize size_in_bytes,
                                                                            sg::memory_heap_contents contents) override
    {
        return note_device_loss_on_error(
            cc::result<sg::memory_heap_handle>(create_dx12_memory_heap(size_in_bytes, contents)), "create_memory_heap");
    }

    void keep_resident_longest(sg::memory_heap const& heap) override;

    [[nodiscard]] cc::result<sg::swapchain_handle> try_create_swapchain(sg::swapchain_description const& desc) override
    {
        return note_device_loss_on_error(cc::result<sg::swapchain_handle>(create_dx12_swapchain(desc)), "create_"
                                                                                                        "swapchain");
    }

    // Bind-path sg::context overrides — thin forwarders to the backend-typed creates above.
    // They unpack the description and downcast the sg layout handle; bodies in dx12_bind.cc.
    [[nodiscard]] cc::result<sg::binding_group_layout_handle> try_create_binding_group_layout(
        cc::span<sg::binding const> bindings,
        cc::span<sg::named_sampler const> static_samplers,
        sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::pipeline_layout_handle> try_create_pipeline_layout(
        sg::pipeline_layout_description const& desc,
        sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::compute_pipeline_handle> try_create_compute_pipeline(
        sg::compute_pipeline_description const& desc,
        sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::raster_pipeline_handle> try_create_raster_pipeline(
        sg::raster_pipeline_description const& desc,
        sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::raytracing_pipeline_handle> try_create_raytracing_pipeline(
        sg::raytracing_pipeline_description const& desc,
        sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::raytracing_shader_table_handle> try_create_raytracing_shader_table(
        sg::raytracing_shader_table_description const& desc,
        sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::binding_group_handle> try_create_binding_group(sg::binding_group_layout_handle layout,
                                                                                cc::span<sg::slotted_view const> views,
                                                                                cc::span<sg::named_sampler const> samplers,
                                                                                sg::lifetime_scope scope) override;

    [[nodiscard]] cc::result<sg::binding_group_handle> try_create_binding_group(sg::binding_group_layout_handle layout,
                                                                                cc::span<sg::named_view const> views,
                                                                                cc::span<sg::named_sampler const> samplers,
                                                                                sg::lifetime_scope scope) override;
    [[nodiscard]] cc::result<sg::staging_binding_group_handle> try_create_staging_binding_group(
        sg::binding_group_layout_handle layout,
        int unbounded_capacity,
        sg::lifetime_scope scope) override;

    // The swapchain uses note_device_removed_if_lost (below) to mark the context lost on a failed Present.
    friend class dx12_swapchain;

    // Device-loss detection; see is_device_lost.
    // Records the sticky loss reason and returns true when the device is removed — either `hr` is a removed/reset code, or the device reports a non-S_OK removed reason.
    // `what` labels the failing op.
    // Call after any HRESULT failure on the device timeline.
private:
    bool note_device_removed_if_lost(HRESULT hr, char const* what)
    {
        HRESULT reason = (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) ? hr : S_OK;
        if (reason == S_OK && _device)
            reason = _device->GetDeviceRemovedReason();
        if (reason == S_OK)
            return false;
        // DRED is empty unless it was armed and the runtime has something to say, so this appends nothing in
        // the default configuration and the whole breadcrumb trail when it was asked for.
        mark_device_lost(
            cc::format("{} (device removed, reason=0x{:08X}){}", what, u32(reason), dred_report(_device.Get())));
        return true;
    }

    // Consults GetDeviceRemovedReason when a create returned an error, so a device-loss-during-create is marked before the throwing façade classifies the failure.
    // Passes the result through unchanged.
    template <class T>
    cc::result<T> note_device_loss_on_error(cc::result<T> r, char const* what)
    {
        if (r.has_error())
            note_device_removed_if_lost(S_OK, what);
        return r;
    }

public:
    /// Asks the device whether it has been removed, and marks the context lost when it has.
    /// Returns whether the device is gone.
    ///
    /// Device loss is otherwise noticed only by an operation that fails on it, so a reset that lands after the
    /// last submit leaves `is_device_lost()` false.
    /// This is the authoritative answer: it consults GetDeviceRemovedReason directly, and folds the DRED report
    /// into the loss reason like every other detection point.
    bool poll_device_removal() { return note_device_removed_if_lost(S_OK, "device removal poll"); }

    sg::submission_token submit_command_list(std::unique_ptr<sg::command_list> cmd) override
    {
        CC_ASSERT(dynamic_cast<dx12_command_list*>(cmd.get()) != nullptr, "command list is not a dx12 command list");
        return submit_dx12_command_list(
            std::unique_ptr<dx12_command_list>(static_cast<dx12_command_list*>(cmd.release())));
    }

    void drop_command_list(std::unique_ptr<sg::command_list> cmd) override
    {
        CC_ASSERT(dynamic_cast<dx12_command_list*>(cmd.get()) != nullptr, "command list is not a dx12 command list");
        drop_dx12_command_list(std::unique_ptr<dx12_command_list>(static_cast<dx12_command_list*>(cmd.release())));
    }

    // Reached through ctx.upload — async CPU→GPU streaming on its own copy queue.
    // Forwards to the async upload system; later direct-queue lists reading the buffer auto-wait on the copy.
    void async_upload_bytes_to_buffer(sg::raw_buffer_handle buffer,
                                      cc::pinned_data<byte const> data,
                                      isize offset_in_bytes) override
    {
        _upload_async.upload_buffer(cc::move(buffer), cc::move(data), offset_in_bytes);
    }

    void async_upload_bytes_to_texture(sg::raw_texture_handle texture,
                                       cc::pinned_data<byte const> data,
                                       sg::subresource_index const& subresource,
                                       sg::texture_region const& region) override
    {
        _upload_async.upload_texture(cc::move(texture), cc::move(data), subresource, region);
    }

    // Reached through ctx.download — async GPU→CPU readback on its own copy queue.
    // Forwards to the async download system; a later direct-queue list writing the buffer auto-waits on the read.
    [[nodiscard]] sg::bytes_future async_download_bytes_from_buffer(sg::raw_buffer_handle buffer,
                                                                    isize offset_in_bytes,
                                                                    isize size_in_bytes) override
    {
        return _download_async.download_buffer(cc::move(buffer), offset_in_bytes, size_in_bytes);
    }

    [[nodiscard]] sg::bytes_future async_download_bytes_from_texture(sg::raw_texture_handle texture,
                                                                     sg::subresource_index const& subresource,
                                                                     sg::texture_region const& region) override
    {
        return _download_async.download_texture(cc::move(texture), subresource, region);
    }

    // Reached through ctx.stream — the same copy queues and the same windows, at the weaker tier.
    [[nodiscard]] sg::stream_upload_handle stream_bytes_to_buffer(sg::raw_buffer_handle buffer,
                                                                  cc::pinned_data<byte const> data,
                                                                  isize offset_in_bytes,
                                                                  sg::stream_scope scope) override
    {
        return _upload_async.stream_buffer(cc::move(buffer), cc::move(data), offset_in_bytes, scope);
    }

    [[nodiscard]] sg::stream_upload_handle stream_bytes_to_texture(sg::raw_texture_handle texture,
                                                                   cc::pinned_data<byte const> data,
                                                                   sg::subresource_index const& subresource,
                                                                   sg::texture_region const& region,
                                                                   sg::stream_scope) override
    {
        return _upload_async.stream_texture(cc::move(texture), cc::move(data), subresource, region);
    }

    [[nodiscard]] sg::stream_upload_handle stream_source_to_buffer(sg::raw_buffer_handle buffer,
                                                                   std::unique_ptr<sg::stream_source> source,
                                                                   isize offset_in_bytes,
                                                                   sg::stream_scope scope) override
    {
        return _upload_async.stream_source_buffer(cc::move(buffer), cc::move(source), offset_in_bytes, scope);
    }

    [[nodiscard]] sg::stream_upload_handle stream_source_to_texture(sg::raw_texture_handle texture,
                                                                    std::unique_ptr<sg::stream_source> source,
                                                                    sg::subresource_index const& subresource,
                                                                    sg::texture_region const& region,
                                                                    sg::stream_scope) override
    {
        return _upload_async.stream_source_texture(cc::move(texture), cc::move(source), subresource, region);
    }

    [[nodiscard]] sg::stream_download_handle stream_bytes_from_buffer(sg::raw_buffer_handle buffer,
                                                                      isize offset_in_bytes,
                                                                      isize size_in_bytes,
                                                                      sg::stream_scope scope) override
    {
        return _download_async.stream_buffer(cc::move(buffer), offset_in_bytes, size_in_bytes, scope);
    }

    [[nodiscard]] sg::stream_download_handle stream_bytes_from_texture(sg::raw_texture_handle texture,
                                                                       sg::subresource_index const& subresource,
                                                                       sg::texture_region const& region,
                                                                       sg::stream_scope) override
    {
        return _download_async.stream_texture(cc::move(texture), subresource, region);
    }

    [[nodiscard]] sg::stream_download_handle stream_to_sink_from_buffer(sg::raw_buffer_handle buffer,
                                                                        sg::stream_sink sink,
                                                                        isize offset_in_bytes,
                                                                        isize size_in_bytes,
                                                                        sg::stream_scope scope) override
    {
        return _download_async.stream_sink_buffer(cc::move(buffer), cc::move(sink), offset_in_bytes, size_in_bytes,
                                                  scope);
    }

    [[nodiscard]] sg::stream_download_handle stream_to_sink_from_texture(sg::raw_texture_handle texture,
                                                                         sg::stream_sink sink,
                                                                         sg::subresource_index const& subresource,
                                                                         sg::texture_region const& region,
                                                                         sg::stream_scope) override
    {
        return _download_async.stream_sink_texture(cc::move(texture), cc::move(sink), subresource, region);
    }

    // The scope is consumed entirely by the sg layer's static check against the resource's usage flags, so the
    // backend never needs it — dx12 already tracks state per subresource, and the one case that is not free is
    // handled at creation by ALLOW_SIMULTANEOUS_ACCESS rather than per transfer.
    void set_stream_upload_ratio(float ratio) override { _upload_async._scheduler.set_stream_ratio(ratio); }
    void set_stream_download_ratio(float ratio) override { _download_async._scheduler.set_stream_ratio(ratio); }
    void set_stream_upload_aging(float per_second) override { _upload_async._scheduler.set_aging_factor(per_second); }
    void set_stream_download_aging(float per_second) override
    {
        _download_async._scheduler.set_aging_factor(per_second);
    }

    // Runtime transfer-resource resizing, reached via ctx.upload / ctx.download.
    // Each records a pending change on the owning system, applied at a later safe point — see the systems and advance_epoch.
    void set_async_upload_window_bytes(isize bytes) override { _upload_async.set_window_bytes(bytes); }
    void set_async_download_window_bytes(isize bytes) override { _download_async.set_window_bytes(bytes); }
    void set_inline_upload_budget(isize bytes) override { _upload_inline.set_budget(bytes); }
    void set_inline_download_budget(isize bytes) override { _download_inline.set_budget(bytes); }

    /// Drains every semantic thread until nothing reports more work.
    /// Costs one atomic load wherever they all have OS threads of their own.
    /// Without them it is a precondition of any GPU wait: a submitted list can be parked on the async-upload completion fence, which only the copy actor signals.
    /// The GPU would never reach the epoch fence, leaving the wait blocked on work only this thread can produce.
    void drain_transfers()
    {
        while (cc::thread_pump_all())
        {
        }
    }

    // Epoch contract — bodies in dx12_epoch.cc.
    // These return sg vocabulary types, so there is no backend-typed twin to forward to; the override is the implementation.

    /// This list's pre-list, created on first request and returned open and recording.
    ///
    /// Whatever is recorded into it runs ahead of the list itself, in the same ExecuteCommandLists call.
    /// A list that never asks for one executes alone, which is the common case and the reason this is lazy.
    [[nodiscard]] ID3D12GraphicsCommandList* acquire_pre_list(dx12_command_list& cmd);

    /// A D3D12 copy queue cannot run layout barriers at all, so it requires the resource in COMMON whichever way the
    /// transfer goes — the direction is accepted and ignored.
    [[nodiscard]] sg::texture_layout async_ready_layout(sg::async_direction) const override
    {
        return sg::texture_layout::general;
    }

    [[nodiscard]] sg::texture_layout current_texture_layout(sg::raw_texture_handle const& texture,
                                                            sg::subresource_range const& range) const override
    {
        auto const t = std::dynamic_pointer_cast<dx12_texture const>(texture);
        CC_ASSERT(t != nullptr, "texture is not a dx12_texture");
        return t->current_layout_of(range);
    }

    [[nodiscard]] sg::epoch current_epoch() const override { return _current_epoch; }
    [[nodiscard]] sg::epoch completed_epoch() const override;
    void do_advance_epoch() override;
    // From the same descs the build records, in dx12_raytracing.cc.
    [[nodiscard]] sg::blas_build_sizes query_blas_build_sizes(cc::span<sg::blas_triangles const> geometries,
                                                              sg::accel_build_flags flags) const override;
    [[nodiscard]] sg::blas_build_sizes query_blas_build_sizes(cc::span<sg::blas_aabbs const> geometries,
                                                              sg::accel_build_flags flags) const override;
    [[nodiscard]] sg::micromap_build_sizes query_micromap_build_sizes(sg::micromap_triangles const& triangles) const override;
    [[nodiscard]] int in_flight_epoch_count() override;
    void retire_completed_epochs() override;
    void do_defer_until_retired(cc::unique_function<void()> fn) override;
    void block_until_submissions_complete() override;
    void block_until_transfers_drained() override;
    void wait_for_epoch(sg::epoch e) override;
    void wait_for_next_inflight_epoch() override;
    [[nodiscard]] bool is_submission_complete(sg::submission_token token) const override;
    [[nodiscard]] bool are_transfers_drained() const override;
    [[nodiscard]] sg::submission_token last_issued_submission() override;
    void arm_completion_signal(u64 submission, u64 epoch) override;

    // The completion_waiter's hooks: park on the GPU timelines or a host wake, and raise that wake.
    void park_for_completion_signal(u64 submission, u64 epoch, u64 wake_generation);
    void wake_completion_signal(u64 generation);

    void shutdown() override;

    [[nodiscard]] cc::result<sg::gpu_memory_usage> query_gpu_memory() const override;
    [[nodiscard]] cc::result<sg::gpu_counters> read_gpu_counters() const override;

    // create_dx12_context fills these in once it has picked an adapter, like every other member here.
    using sg::context::set_adapter_info;

    /// The native objects this context runs on, for whoever must name them to another API, such as an XR runtime's session.
    /// Both are owned by the context; a caller that keeps one past it holds its own reference.
    [[nodiscard]] ID3D12Device* device() const { return _device.Get(); }
    [[nodiscard]] ID3D12CommandQueue* queue() const { return _queue.Get(); }

    /// The context's stat totals, for the transfer systems that count into them.
    [[nodiscard]] sg::impl::stat_totals& stat_totals() { return _stats; }

    ComPtr<IDXGIFactory4> _factory;
    ComPtr<ID3D12Device> _device;
    ComPtr<ID3D12CommandQueue> _queue;

    // What ExecuteIndirect reads a `sg::dispatch_args` record through; created with the device.
    ComPtr<ID3D12CommandSignature> _dispatch_signature;
    // What ExecuteIndirect reads a `D3D12_DRAW_ARGUMENTS` record through; created with the device.
    ComPtr<ID3D12CommandSignature> _draw_signature;
    // What ExecuteIndirect reads a `sg::draw_indexed_args` record through; created with the device.
    ComPtr<ID3D12CommandSignature> _draw_indexed_signature;
    // A mesh draw's, made only where the device has mesh shaders.
    ComPtr<ID3D12CommandSignature> _draw_mesh_signature;

    // Kept for QueryVideoMemoryInfo, which is on IDXGIAdapter3 and has no route through the device.
    // Re-obtaining it per query via EnumAdapterByLuid would work and would cost a COM round trip on a call a dashboard
    // makes every frame.
    ComPtr<IDXGIAdapter3> _adapter;

    // DXR support tier, queried once at creation (D3D12_FEATURE_D3D12_OPTIONS5).
    // NOT_SUPPORTED until set.
    D3D12_RAYTRACING_TIER _raytracing_tier = D3D12_RAYTRACING_TIER_NOT_SUPPORTED;
    bool _unaligned_block_textures = false; // D3D12_OPTIONS8, cached at creation
    bool _extended_image_formats = false; // bgra8_unorm's typed UAV and the 16-bit normalized stores, cached at creation
    bool _readwrite_norm16_image_formats = false; // the 16-bit normalized formats' typed UAV loads, cached at creation
    bool _norm16_filtering = false;               // the 16-bit normalized formats' samples, cached at creation
    bool _withhold_binding_arrays = false;        // dx12_config::withhold_binding_arrays
    bool _withhold_primitive_index = false;       // dx12_config::withhold_primitive_index
    bool _native_16bit_shader_ops = false;        // D3D12_OPTIONS4, cached at creation
    bool _wave_ops = false;                       // D3D12_OPTIONS1, cached at creation
    bool _native_dxil = false;                    // dx12_config::native_dxil
    sg::native_debug_info _native_debug_info
        = sg::native_debug_info::none;         // dx12_config::native_debug_info, or the environment
    bool _int64_shader_ops = false;            // D3D12_OPTIONS1, cached at creation
    bool _double_shader_ops = false;           // D3D12_OPTIONS, cached at creation
    bool _int64_atomics = false;               // D3D12_OPTIONS1 on Shader Model 6.6, cached at creation
    bool _shared_int64_atomics = false;        // D3D12_OPTIONS9's AtomicInt64OnGroupSharedSupported, cached at creation
    bool _unbounded_binding_arrays = false;    // resource binding tier 3, cached at creation
    bool _shader_execution_reordering = false; // SM 6.9 beside ray-tracing pipelines, from the Agility SDK
    bool _opacity_micromap = false;            // DXR 1.2 and SM 6.9, from the Agility SDK
    bool _clusters_and_ptlas = false;          // ClustersAndPTLASSupported, from the preview Agility SDK alone
    bool _vertex_layer_output = false;         // D3D12_OPTIONS, cached at creation
    bool _view_instancing = false;             // D3D12_OPTIONS3's ViewInstancingTier, cached at creation
    bool _mesh_shader = false;                 // D3D12_OPTIONS7's MeshShaderTier, cached at creation
    bool _gpu_upload_heap = false;             // D3D12_OPTIONS16's GPUUploadHeapSupported, from the Agility SDK

    // Where debug-layer messages go; empty means stderr.
    // See set_message_callback.
    cc::unique_function<void(dx12_message_severity, cc::string_view)> _message_callback;

    // The info-queue registration handing messages to this context, and 0 when there is none.
    // Body in dx12_context.create.cc, which owns the debug-layer include; shutdown drops it before the device goes, so no message can reach a dying context.
    u32 _message_callback_cookie = 0;
    void unregister_message_callback();

    // Epoch machinery.
    // The epoch fence is signaled with the epoch value at the end of each epoch; the submission fence is a per-command-list timeline on the same queue.
    // Waits on the epoch fence create a per-call event, so wait_for_epoch stays safe to invoke from any thread.
    ComPtr<ID3D12Fence> _epoch_fence;
    ComPtr<ID3D12Fence> _submission_fence;

    // The completion signal waiter's events, auto-reset and created with the context.
    // A fence registration cannot be withdrawn, so each event lives until shutdown and a stale one only wakes spuriously.
    // `_armed_*` is the target each fence event is registered for, so a re-arm for the same target registers nothing new;
    // touched only by the waiter.
    HANDLE _completion_submission_event = nullptr;
    HANDLE _completion_epoch_event = nullptr;
    HANDLE _completion_wake_event = nullptr;
    u64 _armed_submission = 0;
    u64 _armed_epoch = 0;
    // Parks a thread (or a pump) on the timelines above for the completion asyncs.
    // Created on the first arm, stopped in shutdown.
    std::unique_ptr<sg::impl::completion_waiter> _completion_waiter;

    // The BVH builder's warm-up (sg::builder_warmup), body in dx12_builder_warmup.cc.
    // Started by whichever thread first asks for hardware ray tracing, and joined before shutdown.
    sg::impl::builder_warmup_thread _builder_warmup;
    void warm_up_builder();

    sg::execution_model _execution = sg::execution_model::may_block;

    // Written only by advance (externally synchronized), read concurrently by create/submit/drop.
    sg::epoch _current_epoch = sg::epoch::first;

    // create / submit / drop are thread-safe, so the shared bookkeeping they touch is synchronized:
    //  - _open_command_lists: bumped per create, dropped per submit/drop — a lock-free counter.
    //  - _next_submission: the next completion token, guarded together with the ExecuteCommandLists + Signal in submit,
    //    so token order equals queue/signal order; out-of-order signals could move the fence value backwards.
    std::atomic<int> _open_command_lists = 0; // must reach 0 before advance — lists cannot span epochs
    // cc::mutex's value ctor is explicit, so the type is named rather than left to `= {…}`.
    cc::mutex<sg::submission_token> _next_submission = cc::mutex<sg::submission_token>(sg::submission_token::first);
    // The last token submitted, published under _next_submission once its list is executed and signaled:
    // that list's waits on async uploads were fixed before, so no value reserved after reading it is among them.
    std::atomic<u64> _last_submitted_token = 0;

    // Hands each open command list a dense access-tracking slot, a backend helper for concurrent recording.
    // Acquired at create, released at submit/drop.
    // Each resource separately tracks how many open lists are using it, and promotes when its last active slot finalizes.
    // Internally synchronized.
    sg::command_list_slot_allocator _command_list_slots;

    cc::mutex<dx12_epoch_state> _epoch_state;

    // Extra systems — owned by value, constructed with *this.
    // The command-allocator pool recycles command allocators (epoch-gated) and command lists per queue.
    dx12_command_allocator_pool _cmd_pool;

    // Hands every copyable resource its per-direction completion timelines, and takes them back when it dies.
    // Brought up before any resource can be created and torn down after the last one is gone.
    dx12_completion_group_pool _group_pool;

    // Inline host↔device transfer over UPLOAD / READBACK ring buffers on the direct queue.
    // Initialized in create_dx12_context: ring buffers mapped, download actor started.
    dx12_upload_inline_system _upload_inline;
    dx12_download_inline_system _download_inline;

    // Async CPU→GPU streaming on its own copy queue, reached via ctx.upload.
    // Owns its staging ring and copy actor; initialized in create_dx12_context.
    dx12_upload_async_system _upload_async;

    // Async GPU→CPU readback on its own copy queue, reached via ctx.download.
    // Owns its readback staging ring and copy actor; initialized in create_dx12_context.
    dx12_download_async_system _download_async;

    // GPU-query heap pool, reached via cmd.query.
    // Leases timestamp query heaps to recording lists and caches the direct queue's timestamp frequency.
    // Initialized in create_dx12_context, after the queue exists.
    dx12_query_system _query_system;

    // Transient buffers created in the open epoch, registered here so advance_epoch can auto-expire them.
    // Their placed storage in ctx.transient's heap is reused by the next epoch.
    // Weak, so this never keeps a buffer alive.
    // Guarded because create runs on any thread while advance runs on the driver thread.
    cc::mutex<cc::vector<std::weak_ptr<sg::raw_buffer const>>> _transient_expiring;

    // Transient textures created in the open epoch, auto-expired at advance_epoch just like buffers.
    // Dedicated for now, with no bump storage to reuse, but expiry still honours the transient contract.
    cc::mutex<cc::vector<std::weak_ptr<sg::raw_texture const>>> _transient_expiring_textures;

    // Transient TLASes built in the open epoch, expired at advance_epoch with the storage they were placed in.
    cc::mutex<cc::vector<std::weak_ptr<sg::tlas const>>> _transient_expiring_tlases;

    // Placed transient resources whose epochs retired, for the next epoch's creates at the same place to take again.
    // Shared, so a finalizer giving one back never outlives it.
    std::shared_ptr<dx12_placed_pool> _placed_pool = std::make_shared<dx12_placed_pool>();

    /// The finalizer of a placed transient resource: once the GPU is done with it, `resource` goes back to the pool as `k`.
    [[nodiscard]] cc::unique_function<void()> give_back_to_pool(dx12_placed_pool::key const& k,
                                                                ComPtr<ID3D12Resource> resource,
                                                                sg::memory_heap_handle heap) const
    {
        return [pool = std::weak_ptr<dx12_placed_pool>(_placed_pool), k, resource = cc::move(resource),
                heap = cc::move(heap)]() mutable
        {
            if (auto const p = pool.lock())
                p->give(k, cc::move(resource), cc::move(heap));
        };
    }

    // Shader-visible CBV/SRV/UAV heap binding_groups allocate their descriptor tables from.
    // Initialized in create_dx12_context.
    dx12_descriptor_heap _descriptor_heap;
    dx12_software_pool _software_pool = {*this};

    // Shader-visible SAMPLER heap dynamic samplers are written into — a separate heap, since D3D12 binds one of each type.
    // Same transient/persistent split as _descriptor_heap; initialized in create_dx12_context.
    dx12_descriptor_heap _sampler_heap;

    // The sampler states root signatures bind through tables instead of as static samplers, interned in _sampler_heap.
    dx12_sampler_interner _sampler_interner;

    // Non-shader-visible RTV / DSV heaps render-target / depth-stencil views are created into; CPU-only, bound via the output-merger.
    // Built by dx12_cpu_descriptor_heap::create in create_dx12_context.
    std::unique_ptr<dx12_cpu_descriptor_heap> _rtv_heap;
    std::unique_ptr<dx12_cpu_descriptor_heap> _dsv_heap;

    // The non-shader-visible CBV/SRV/UAV heap a fill or a clear writes the CPU half of its UAV into, one slot per list.
    std::unique_ptr<dx12_cpu_descriptor_heap> _uav_clear_heap;
};

namespace sg
{
/// Creates a dx12-backed sg::context.
/// Returns an error, never asserts, on environment failure — no adapter, device creation refused, and the like.
/// Only callers that link the dx12 backend see it.
[[nodiscard]] cc::result<context_handle> create_dx12_context(backend::dx12::dx12_config const& config = {});

/// Every adapter that supports D3D12 at feature level 11_0, in DXGI's order, WARP included, described as a context on it would describe it.
/// Pass one's `luid` to `dx12_config::adapter_luid` to create a context on it; `SC_DX12_ADAPTER` is not applied here.
/// Creates no device.
[[nodiscard]] cc::vector<adapter_info> enumerate_dx12_adapters();
} // namespace sg

namespace sg::backend::dx12
{
/// Whether this host has a D3D12-capable hardware adapter, answered without creating a device.
/// The DXGI probe runs once per process: adapters do not come and go under a running test suite, and the question costs a factory.
/// `SC_DX12_ADAPTER=warp` or `none` is read on every call and makes the answer false; see dx12_adapter.
[[nodiscard]] bool has_hardware_adapter();
} // namespace sg::backend::dx12

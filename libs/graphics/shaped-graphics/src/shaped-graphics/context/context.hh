#pragma once

#include <clean-core/common/macros.hh>
#include <clean-core/container/pinned_data.hh>
#include <clean-core/container/small_vector.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/error/result.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_backlog.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/thread.hh>
#include <clean-core/thread/thread_pump.hh>
#include <shaped-graphics/bytes_future.hh>
#include <shaped-graphics/context/adapter_info.hh>
#include <shaped-graphics/context/cached.hh>
#include <shaped-graphics/context/capabilities.hh>
#include <shaped-graphics/context/device_error.hh>
#include <shaped-graphics/context/download.hh>
#include <shaped-graphics/context/gpu_metrics.hh>
#include <shaped-graphics/context/impl/debug_windows.hh>
#include <shaped-graphics/context/impl/device_lifecycle.hh>
#include <shaped-graphics/context/metrics.hh>
#include <shaped-graphics/context/persistent.hh>
#include <shaped-graphics/context/transient.hh>
#include <shaped-graphics/context/uncached.hh>
#include <shaped-graphics/context/upload.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/present/swapchain.hh>
#include <shaped-graphics/raytracing/acceleration_structure.hh>
#include <shaped-graphics/resource/texture_region.hh>
#include <shaped-graphics/routine/routine_registry.hh>
#include <shaped-graphics/transfer/stream.hh>
#include <shaped-graphics/transfer/stream_sink.hh>
#include <shaped-graphics/types.hh>

/// Mutable entry point to a graphics backend: the factory for command lists and GPU resources.
/// Abstract — a backend subclasses it (e.g. sg::backend::vulkan::vulkan_context), and you obtain one from that backend's sg::create_<backend>_context(config).
/// Must outlive every command list and resource it creates.
/// A backend's destructor runs shutdown() for you; call it yourself only to release the device early.
/// Each entry point says whether it is free-threaded or bound by threading() — see libs/graphics/shaped-graphics/docs/concepts/threading.md.
class sg::context
{
    // Declared first, so it is destroyed last: a backend's teardown still releases device resources in the base's members.
    cc::optional<impl::device_lifecycle_hold> _device_lifecycle_hold;

public:
    virtual ~context();

    /// The backend kind driving this context — a coarse tag, not the concrete type.
    [[nodiscard]] backend_kind backend() const { return _backend; }

    /// Bytecode formats this context can build pipelines from, most-preferred first.
    /// Never empty; a shader in any other format is rejected at pipeline creation.
    [[nodiscard]] cc::span<shader_format const> accepted_shader_formats() const { return _accepted_shader_formats; }

    /// Whether this context can build pipelines from `format`.
    [[nodiscard]] bool accepts_shader_format(shader_format format) const;

    /// Whether this context has a capability at all — see sg::feature for what "at all" means and why the set is small.
    ///
    /// Defaults to false for everything, so a backend reports what it has implemented rather than failing at the call
    /// site — which is what lets a test skip cleanly instead of asserting.
    [[nodiscard]] virtual bool supports(feature f) const
    {
        (void)f;
        return false;
    }

    /// Every feature `supports` answers yes for.
    [[nodiscard]] feature_set supported_features() const;

    /// How this context provides `f`: `absent` exactly where `supports(f)` is false, whatever the backend.
    /// A caller choosing an algorithm by cost asks this; portability never depends on it.
    [[nodiscard]] feature_implementation implementation_of(feature f) const
    {
        return supports(f) ? implementation_of_supported(f) : feature_implementation::absent;
    }

    /// The pool a build with `accel_build_flag::software_trace` writes into, where this backend keeps one: dx12 and vulkan.
    [[nodiscard]] virtual impl::software_acceleration_pool* software_pool() { return nullptr; }

    /// What building `geometries` into a BLAS with `flags` takes, which storage the caller places for that build must hold at least:
    /// the flow is these sizes, then a placement in a memory_heap, then cmd.raytracing.build_blas with it.
    /// It reads the geometries' counts, formats, poses and micromaps, never their bytes, and may be asked from any thread.
    /// Requires ray tracing, as the build does; `geometries` must be what the build is given.
    [[nodiscard]] blas_build_sizes blas_build_sizes_for(cc::span<blas_triangles const> geometries,
                                                        accel_build_flags flags = accel_build_flag::fast_trace) const;
    [[nodiscard]] blas_build_sizes blas_build_sizes_for(cc::span<blas_aabbs const> geometries,
                                                        accel_build_flags flags = accel_build_flag::fast_trace) const;
    /// What building `triangles` into an opacity micromap takes, as blas_build_sizes_for does for a BLAS; requires sg::feature::opacity_micromap.
    [[nodiscard]] micromap_build_sizes micromap_build_sizes_for(micromap_triangles const& triangles) const;

    /// What `shader` needs that this context lacks, which is what building a pipeline from it would be refused for.
    /// Empty for a shader whose `required_features` is unknown: nothing about it can be named.
    [[nodiscard]] feature_set missing_features(compiled_shader const& shader) const;

    /// The numeric bounds a portable caller stays inside.
    /// See sg::device_limits.
    [[nodiscard]] device_limits const& limits() const { return _limits; }

    /// Whether this context refuses what WebGPU refuses and the other backends run, where checking it costs every
    /// dispatch and draw: a buffer written through one binding and read through another in one dispatch or draw.
    /// **Off by default**; sg's own tests turn it on, and a program can in its debug builds.
    /// Set it before creating the binding groups and recording the command lists it should cover.
    /// See libs/graphics/shaped-graphics/docs/concepts/bindings.md.
    [[nodiscard]] bool portability_checks() const { return _portability_checks.load(cc::memory_order_relaxed); }
    void set_portability_checks(bool enabled) { _portability_checks.store(enabled, cc::memory_order_relaxed); }

    /// Whether a mesh-shaded pipeline shaped-shader-library describes is drawn as its polyfill: a compute pass and a
    /// draw (libs/graphics/shaped-graphics/docs/concepts/mesh-polyfill.md).
    /// **`where_missing` by default**: a device without a mesh stage draws it this way, and one with a mesh stage draws
    /// it natively, which measured faster than the polyfill on every device that has both.
    /// Set it before acquiring the pipelines it should cover.
    [[nodiscard]] polyfill_use mesh_polyfill() const { return _mesh_polyfill.load(cc::memory_order_relaxed); }
    void set_mesh_polyfill(polyfill_use use) { _mesh_polyfill.store(use, cc::memory_order_relaxed); }

    /// Whether this backend draws a pipeline whose description holds a `mesh_polyfill`.
    [[nodiscard]] virtual bool draws_mesh_polyfill() const { return false; }

    /// Whether a pipeline with a geometry stage that shaped-shader-library describes is drawn as its polyfill: a
    /// compute pass and a draw over the mesh polyfill's words (SGL's CHK-525).
    /// **`never` by default**: a polyfill is opt-in until its benchmark against the native stage has run.
    /// Set it before acquiring the pipelines it should cover.
    [[nodiscard]] polyfill_use geometry_polyfill() const { return _geometry_polyfill.load(cc::memory_order_relaxed); }
    void set_geometry_polyfill(polyfill_use use) { _geometry_polyfill.store(use, cc::memory_order_relaxed); }

    /// Whether this backend draws a pipeline whose `mesh_polyfill` stands for a geometry stage.
    [[nodiscard]] virtual bool draws_geometry_polyfill() const { return false; }

    /// How a polyfilled geometry stage is drawn where `geometry_polyfill` asks for it.
    /// `mesh` is taken where the device has `feature::mesh_shader` and the backend `draws_geometry_mesh_route`, and
    /// `compute` otherwise.
    /// **`mesh` by default**: on an Apple M4 it drew a third faster in one draw, and many times faster over many draws,
    /// each of which splits the compute route's pass (`sg geometry polyfill - a frame through a geometry stage …`).
    /// Set it before acquiring the pipelines it should cover.
    [[nodiscard]] sg::geometry_polyfill_route geometry_polyfill_route() const
    {
        return _geometry_polyfill_route.load(cc::memory_order_relaxed);
    }
    void set_geometry_polyfill_route(sg::geometry_polyfill_route route)
    {
        _geometry_polyfill_route.store(route, cc::memory_order_relaxed);
    }

    /// Whether this backend draws a mesh pipeline that stands for a geometry stage, `geometry_mesh_corners`.
    [[nodiscard]] virtual bool draws_geometry_mesh_route() const { return false; }

    /// Whether a pipeline with tessellation stages that shaped-shader-library describes is drawn as their polyfill:
    /// compute passes over D3D's tessellator and a draw of the points (SGL's CHK-527).
    /// **`never` by default**, opt-in until its benchmark against the native stages has run.
    /// Set it before acquiring the pipelines it should cover.
    [[nodiscard]] polyfill_use tessellation_polyfill() const
    {
        return _tessellation_polyfill.load(cc::memory_order_relaxed);
    }
    void set_tessellation_polyfill(polyfill_use use) { _tessellation_polyfill.store(use, cc::memory_order_relaxed); }

    /// Whether this backend draws a pipeline whose description holds a `tessellation_polyfill`.
    [[nodiscard]] virtual bool draws_tessellation_polyfill() const { return false; }

    /// Whether `dispatch_rays` checks every instance of every bound tlas against the hit records it reaches.
    /// A record past the shader table or of the wrong kind is undefined behavior on every backend.
    /// On metal a record past the table can fault the GPU, so `dispatch_rays` skips a dispatch that reaches one.
    /// So this is a correctness check rather than a portability one, and `portability_checks` does not govern it.
    /// **On by default wherever `CC_ASSERT` is compiled in**, and off in release builds.
    /// It costs a copy of each tlas's instances at build, and a walk of them per shader table and command list.
    /// A caller whose shaders trace with a geometry multiplier other than the ray count turns it off, since the check assumes that multiplier.
    /// Set it before building the tlases and creating the binding groups it should cover.
    /// See libs/graphics/shaped-graphics/docs/concepts/raytracing-pipeline.md.
    [[nodiscard]] bool hit_record_checks() const { return _hit_record_checks.load(cc::memory_order_relaxed); }
    void set_hit_record_checks(bool enabled) { _hit_record_checks.store(enabled, cc::memory_order_relaxed); }

    /// Whether `ctx.create_swapchain` can be given a `headless_extent` on this context.
    ///
    /// A build-and-device fact rather than a preference, and it differs by backend for a real reason: vulkan needs
    /// VK_EXT_headless_surface plus VK_KHR_swapchain, while dx12 emulates the whole thing with ordinary render-target
    /// textures and therefore always can.
    [[nodiscard]] bool supports_headless_present() const { return supports(feature::headless_present); }

    /// The threading guarantees this backend provides (see libs/graphics/shaped-graphics/docs/concepts/threading.md).
    [[nodiscard]] thread_model threading() const { return _thread_model; }

    /// Whether the calling thread may make the calls the thread model binds: always under multi_threaded,
    /// on main under main_thread, and on the creating thread under single_threaded.
    [[nodiscard]] bool is_on_device_thread() const;

    /// Asserts is_on_device_thread(); every bound entry point of a thread-bound backend calls it.
    void assert_on_device_thread() const;

    /// Whether a caller may block on this context at all — see sg::execution_model.
    ///
    /// A backend property, not a preference: a browser cannot wait, so nothing a caller sets could make it able to.
    /// sg hands a caller no way to block, so what asks is sg's own code: the routine tick, and a registry clear that would wait for background work.
    [[nodiscard]] virtual execution_model execution() const { return execution_model::may_block; }

    /// Whether this context lets a shader run with a weaker float guarantee than its source states, where the backend
    /// keeps nothing stricter: only a WebGPU context created with `webgpu_config::weakens_float_guarantees`.
    /// shaped-shader-library asks it, so SGL compiles such an entry point at `.fast` with a warning rather than
    /// refusing it (SGL's EMIT-185).
    [[nodiscard]] virtual bool weakens_float_guarantees() const { return false; }

    /// Whether SGL shaders for this context are written as SPIR-V by SGL itself rather than compiled through DXC, where
    /// SGL has a lowering for them yet: a vulkan context, unless it was created with `vulkan_config::native_spirv` off.
    /// shaped-shader-library asks it, as it asks `weakens_float_guarantees`.
    [[nodiscard]] virtual bool prefers_native_spirv() const { return false; } // vulkan overrides: true by default

    /// The same of DXIL: a dx12 context, unless it was created with `dx12_config::native_dxil` off.
    [[nodiscard]] virtual bool prefers_native_dxil() const { return false; } // dx12 overrides: true by default
    /// What SGL's own SPIR-V and DXIL carry of the source, for a debugger (EMIT-257): the config's `native_debug_info`,
    /// or `SC_SG_NATIVE_DEBUG_INFO` where it is set (`native_debug_info_from_environment`).
    [[nodiscard]] virtual sg::native_debug_info native_debug_info() const { return sg::native_debug_info::none; }

    /// The home the bound calls run in, or null when there is none to move to.
    ///
    /// The main thread's under main_thread, null otherwise: a single_threaded context's creating thread has no home unless the application gives it one.
    /// sg's own asyncs move there before touching the device, which is what keeps the free-threaded surface free.
    [[nodiscard]] cc::async_scheduler* device_home() const { return _device_home; }

    /// Whether the GPU device has been lost — driver reset, TDR, removed adapter.
    /// Sticky once set: the context is unusable and must be torn down and recreated.
    /// Submit / advance / fence waits and the throwing create façades raise sg::device_lost_exception once this is true.
    /// Device loss surfaces on the `try_*` surface only as an ordinary, unclassified error, so a caller polling it must check this to break its retry loop.
    [[nodiscard]] bool is_device_lost() const { return _device_lost.load(cc::memory_order_acquire); }

    /// Backend-provided reason the device was lost; empty while the device is healthy.
    /// Read it only once is_device_lost() is true: a backend may be writing it from its own thread until then.
    [[nodiscard]] cc::string_view device_loss_reason() const { return _device_loss_reason; }

    /// Take everything the backend reported since the last call, in the order it saw them.
    ///
    /// **The deferred half of error reporting**, for failures that arrive after the call that caused them — see
    /// sg::device_error.
    /// Drain it once a frame: entries accumulate until taken, so a caller that never asks grows a list rather than
    /// losing anything.
    /// Safe from any thread; the backends push into it from wherever they observe the failure.
    [[nodiscard]] cc::vector<device_error> take_pending_errors();

    /// Long-lived GPU resources: `ctx.persistent.create_raw_buffer(...)`.
    /// Bound by the thread model.
    context_persistent_scope persistent;

    /// Per-frame scratch, recycled when the epoch retires: `ctx.transient.create_raw_buffer(...)`.
    /// Bound by the thread model.
    context_transient_scope transient;

    /// Async host→device streaming off the frame path: `ctx.upload.bytes_to_buffer(...)`.
    /// Bound by the thread model., since it queues device work; awaiting what it returns is free.
    context_upload_scope upload;

    /// Async device→host readback off the frame path: `ctx.download.bytes_from_buffer(...)`.
    /// Bound by the thread model., since it queues device work; awaiting what it returns is free.
    context_download_scope download;

    /// Bulk transfers that may take a while, with priority / progress / cancellation: `ctx.stream.bytes_to_buffer(...)`.
    /// The weaker sibling of upload / download: no automatic command-list synchronization, a handle instead.
    /// Bound by the thread model., since it queues device work; awaiting what it returns is free.
    context_stream_scope stream;

    /// Raw, uncached layout / pipeline factory: `ctx.uncached.create_binding_group_layout(...)` — prefer `ctx.cached`.
    /// Layouts, samplers and the `_async` pipeline builds are free-threaded; the synchronous pipeline creates are bound.
    context_uncached_scope uncached;

    /// Deduplicated, async layout / pipeline cache: `ctx.cached.acquire_compute_pipeline(...)`.
    /// Free-threaded.
    context_cached_scope cached;

    /// Work started against this context that nobody has to await — pipeline builds, or what a routine kicks off on the frame path.
    /// Such work references the context, so `routines.clear()` waits for it, and a test awaits `ctx.backlog.settled()` before it ends.
    cc::async_backlog backlog = cc::async_backlog("sg.context");

    /// Per-context render-routine registry (see routine_registry / render_routine).
    /// Routines are reached by type through `sg::render_routine::acquire_exclusive(cmd)`, or `acquire(cmd)` to only read.
    /// Touch this to `prewarm<...>()` before opening a list, or to `evict<R>()` / `clear()` cached routine GPU state early.
    /// Cleared on shutdown.
    routine_registry routines;

    /// What the context reports about its device and its own activity: `ctx.metrics.adapter()`, `ctx.metrics.stats()`.
    /// Free-threaded.
    context_metrics_scope metrics;

    /// Opens a new command list, already recording.
    /// Bound by the thread model.
    /// Single-use: submit or drop it exactly once, in the epoch it was opened in.
    /// Throws sg::device_lost_exception if the device has been lost; any other creation failure is an internal bug and aborts.
    [[nodiscard]] std::unique_ptr<command_list> create_command_list();

    /// Creates a swapchain that presents into the window named by `desc` (see swapchain_description).
    /// Bound by the thread model.
    /// Throwing façade over try_create_swapchain — sg::device_lost_exception if the device was lost, sg::swapchain_creation_exception on a bad handle / format / DXGI error.
    [[nodiscard]] swapchain_handle create_swapchain(swapchain_description const& desc = {});

    /// The fallible core behind create_swapchain: returns a swapchain or a cc::error, never throws.
    /// A backend that cannot present (no windowing) returns an error.
    /// Device loss is marked but still surfaces here as an error — the throwing façade classifies it.
    [[nodiscard]] virtual cc::result<swapchain_handle> try_create_swapchain(swapchain_description const& desc = {}) = 0;

    /// Submits a command list for execution and consumes it, returning a token for its completion.
    /// Bound by the thread model.
    virtual submission_token submit_command_list(std::unique_ptr<command_list> cmd) = 0;

    /// Submits `cmd` and presents `sc`'s acquired back buffer — the way to present.
    /// Bound by the thread model.
    /// `cmd` must contain this frame's rendering into the back buffer acquired from `sc`.
    /// The back buffer's final transition to the present layout is folded into `cmd` rather than recorded on a separate list.
    submission_token submit_command_list_and_present(swapchain& sc, std::unique_ptr<command_list> cmd);

    /// Discards a command list unsubmitted and consumes it — the same as letting it go out of scope.
    /// Bound by the thread model.
    virtual void drop_command_list(std::unique_ptr<command_list> cmd) = 0;

    // Epochs — frame-level GPU lifetime + CPU↔GPU sync.
    // See libs/graphics/shaped-graphics/docs/concepts/epochs.md.
    // Bound by the thread model, all of them, except the completion asyncs, which are free-threaded.
public:
    /// The layout a texture must be in for an async or streaming transfer of `direction` to copy it without a barrier
    /// of its own.
    /// `general` on both backends today, whichever way the transfer goes — dx12 because its copy queue cannot run a
    /// layout barrier at all, vulkan because one layout for both directions is what needs no extra machinery.
    /// issue: perf-sg-direction-specific-async-layout carries what honouring the direction would take.
    /// `cmd.prepare_for_async` is what a caller writes; this is the seam it resolves through.
    [[nodiscard]] virtual texture_layout async_ready_layout(async_direction direction) const = 0;

    /// The layout `range` of `texture` is in as of the last submitted command list.
    /// A range spanning subresources in different layouts reports the first one, which is all a whole-subresource
    /// transfer needs.
    [[nodiscard]] virtual texture_layout current_texture_layout(raw_texture_handle const& texture,
                                                                subresource_range const& range) const = 0;

    /// Settle `range` of `texture` into the layout an async or streaming transfer of `direction` needs, and return the
    /// token of the submit that did it — nullopt when the texture was already there and nothing was submitted.
    ///
    /// A transfer queue cannot move a layout for itself: a D3D12 copy queue runs no layout barriers at all, and a
    /// vulkan transfer queue that runs them puts a claim on a timeline the validation layer reads in submit-call
    /// order rather than in GPU order.
    /// So the direct queue does it, here, as a throwaway command list holding one transition.
    /// The one exception is a fresh vulkan texture's transition out of UNDEFINED, which its first async upload claims
    /// and submits itself; a later upload into that texture then finds it async-ready here and submits nothing.
    ///
    /// **It warns, once per texture**, because the caller could have avoided the submit entirely by recording
    /// `cmd.prepare_for_async` on a list they were already building.
    /// There is no opt-out on purpose: doing that is both the fix and the thing the warning asks for.
    [[nodiscard]] cc::optional<submission_token> prepare_texture_for_async(raw_texture_handle const& texture,
                                                                           subresource_range const& range,
                                                                           async_direction direction);

    /// The epoch new work is currently recorded into.
    [[nodiscard]] virtual epoch current_epoch() const = 0;

    /// The latest epoch whose GPU work has fully finished (its resources are reclaimable).
    [[nodiscard]] virtual epoch completed_epoch() const = 0;

    /// Closes the current epoch and opens the next, gating all its GPU work behind one fence value.
    /// Every command list opened this epoch must already be submitted or dropped.
    /// This epoch's garbage becomes reclaimable once that fence signals.
    /// It also records each counted stat's change over the closing epoch into `cc::rec`, under its `sg.` name.
    ///
    /// **It never waits.** Bounding pipelining depth is a separate decision, and it is spelled either way:
    /// `try_advance_epoch(N)` declines instead of advancing, and `epochs_in_flight_completion(N)` settles once the depth is back inside the bound.
    void advance_epoch();

    /// How many epochs have been advanced past but not yet retired.
    /// The pipelining depth a caller throttles against: 0 means the GPU has caught up with everything closed so far.
    /// Not const: it reads the epoch FIFO, which lives under the same lock a retire sweep takes.
    [[nodiscard]] virtual int in_flight_epoch_count() = 0;

    /// Advance only if that would leave at most `allowed_in_flight` epochs in flight; false when it declined.
    ///
    /// **The declining throttle**, and the twin of `epochs_in_flight_completion`: the same bound expressed as a decision rather than an await.
    /// For a caller that would rather do something else with the frame than park in it.
    /// A declined advance retires what it can first, so a caller that keeps asking makes progress.
    [[nodiscard]] bool try_advance_epoch(int allowed_in_flight);

    /// Reclaims everything owned by epochs the GPU has finished, and settles the completion asyncs that are now due.
    /// Safe to call at any time and from any thread, but not concurrently with advance_epoch; also runs implicitly after the waits below.
    void process_completed_epochs();

    /// What a pipeline's shaders write their print and assert records into; a backend's bind binds the recording epoch's window.
    [[nodiscard]] impl::debug_windows& debug_windows() { return _debug_windows; }

    /// Runs `fn` once the GPU has finished every epoch up to and including the current one.
    /// Runs on sg's retire sweep (`process_completed_epochs`, or the drain at shutdown), never inline in this call,
    /// except on a context already shut down, where nothing retires again and `fn` runs immediately.
    /// Callbacks registered for the same epoch run in registration order.
    /// At shutdown every outstanding callback runs after the GPU is idle and before the device is released.
    /// webgpu is the one exception to "idle": it cannot wait, so it runs them unretired, which is safe there because every WebGPU object is reference counted.
    ///
    /// For state foreign code allocated on the device — a vendor SDK's handle — which sg's own deferred destruction cannot see.
    /// Safe from any thread.
    void defer_until_retired(cc::unique_function<void()> fn);

    /// Settles when `e`'s GPU work has finished — how a caller learns an epoch is done without waiting for it.
    ///
    /// An epoch already retired hands back a node that is ready, so a caller never has to special-case the past.
    /// It settles from the backend's own GPU signal, so nobody has to sweep or wait for it to arrive.
    /// Without threads there is no thread to take that signal, and a sweep of the pumps settles it instead.
    /// Settles as an error once the device is lost, or when the context shuts down first.
    [[nodiscard]] cc::shared_async<cc::unit const> epoch_completion(epoch e);

    /// Settles when the command list behind `token` has finished executing — the async form of is_submission_complete.
    /// `not_submitted` never settles, matching what the poll reports.
    [[nodiscard]] cc::shared_async<cc::unit const> submission_completion(submission_token token);

    /// Settles once the GPU is idle AND every sg actor has drained.
    ///
    /// Draining the GPU is not on its own a completion guarantee: the readback actor delivers a download's bytes on its own thread, after the copy the GPU finished.
    /// So this waits on the GPU, then on the actors, then on every closed epoch, and a `bytes_future` submitted before it is delivered once it settles.
    ///
    /// **Nobody has to pump, poll or advance for it to settle**: GPU progress arrives through the backend's fence and
    /// timeline signals, and the transfer actors report their own drain.
    /// Without threads, whatever sweeps the pumps settles it, since no thread is left to wait on the GPU.
    /// It retires epochs in its own segments, so it is awaited under `process_completed_epochs`' rule: never while
    /// another thread advances the epoch.
    /// Cold, like every coroutine; settles as an error once the device is lost, or when the context shuts down first.
    [[nodiscard]] cc::shared_async<cc::unit> idle_completion();

    /// Settles once at most `allowed_in_flight` epochs are still in flight, retiring as it goes.
    ///
    /// **The per-frame back-pressure spelling**: a windowed renderer awaits it once a frame with its swapchain's back-buffer count.
    /// Awaited under `process_completed_epochs`' rule: never while another thread advances the epoch.
    [[nodiscard]] cc::shared_async<cc::unit> epochs_in_flight_completion(int allowed_in_flight);

    /// Settles once every print and assert record a shader wrote so far has been decoded and logged.
    ///
    /// **A record reaches the log only after its epoch retires**, so whoever ends before that hands a failed assert to whatever runs next.
    /// A test harness awaits this as each test's last step, which is what bills the assert to the test that dispatched it.
    /// It closes the recording epoch where a pipeline wrote records in it, so every command list of that epoch must be submitted or dropped.
    /// Ready at once when nothing is due, which a context without SC_SHADER_DIAGNOSTICS always is.
    /// Awaited under `process_completed_epochs`' rule: never while another thread advances the epoch.
    [[nodiscard]] cc::shared_async<cc::unit> diagnostics_settled();

    /// Whether the command list that produced this token has finished executing.
    [[nodiscard]] virtual bool is_submission_complete(submission_token token) const = 0;

    /// Releases all backend resources; the context is unusable afterwards.
    /// Bound by the thread model.
    /// Idempotent, and run for you by a backend's destructor.
    virtual void shutdown();

    [[nodiscard]] bool is_shut_down() const { return _is_shut_down; }

    /// One backend texture or buffer, counted alive against its context from construction to destruction.
    /// A backend resource holds one as a member, so every release path counts exactly once.
    /// The context must outlive every resource created from it: its destructor asserts the count is zero.
    class live_resource
    {
    public:
        explicit live_resource(context& ctx) : _ctx(&ctx) { _ctx->_live_resources.fetch_add(1); }
        ~live_resource() { _ctx->_live_resources.fetch_sub(1); }
        live_resource(live_resource const&) = delete;
        live_resource& operator=(live_resource const&) = delete;

    private:
        context* _ctx = nullptr;
    };

    /// How many backend textures and buffers created from this context are alive.
    [[nodiscard]] isize live_resource_count() const { return _live_resources.load(); }

protected:
    /// Takes the device lifecycle lock until this context is fully destroyed, members included.
    /// A backend's destructor calls it first; see impl/device_lifecycle.hh for the driver deadlock it exists for.
    void hold_device_lifecycle_until_destroyed()
    {
        if (!_device_lifecycle_hold.has_value())
            _device_lifecycle_hold.emplace_value();
    }

    /// `accepted_shader_formats` must be non-empty, most-preferred first.
    context(backend_kind backend, thread_model threading, cc::span<shader_format const> accepted_shader_formats);

    /// How this backend provides a feature `supports` answers yes for; `implementation_of` answers the rest.
    [[nodiscard]] virtual feature_implementation implementation_of_supported(feature f) const
    {
        (void)f;
        return feature_implementation::native;
    }

    /// Records which adapter the backend picked.
    /// Called once during creation, before the context is handed out; the adapter cannot change afterwards.
    /// Records which GPU this context runs on, and stamps it into recordings.
    ///
    /// The stamp registration happens here rather than at backend start-up because this is the one point every backend
    /// already goes through, and the first adapter to arrive is the one a recording describes.
    void set_adapter_info(adapter_info info);

    /// Which stats this backend counts; the rest read zero and say so through `stats::is_counted`.
    /// Every stat unless a backend names fewer, once during creation, before the context is handed out.
    void set_counted_stats(stat_set counted) { _stats.set_counted(counted); }

private:
    /// `settle_due_completions` under its `settling` lock, which is what makes a returning call complete.
    void impl_settle_due_completions();

    /// What an outstanding completion async waits for.
    enum class completion_kind : u8
    {
        epoch,
        submission,
        transfers_drained, // no target: every transfer actor has delivered what it was given
    };

    /// One outstanding completion async: what it is waiting on, and the node to push.
    ///
    /// Kept only until it settles, so a frame loop that never asks for one pays nothing, and one that does pays a
    /// vector entry until the signal that settles it.
    struct pending_completion
    {
        u64 target = 0;
        completion_kind kind = completion_kind::epoch;
        cc::shared_async<cc::unit> node;
    };

    /// The bookkeeping shared by the pending list: what was last armed, and whether the signals stopped.
    /// Defined in context.cc.
    struct completion_signals;

    /// Hand back the node for `target`, minting one on a miss and making sure something will signal it.
    /// Already-settled targets never reach here — the public entry points answer those with a ready node.
    [[nodiscard]] cc::shared_async<cc::unit const> completion_for(u64 target, completion_kind kind);

    /// The coroutines behind idle_completion and epochs_in_flight_completion, which place them on the device's home.
    [[nodiscard]] cc::shared_async<cc::unit> idle_completion_steps();
    [[nodiscard]] cc::shared_async<cc::unit> epochs_in_flight_steps(int allowed_in_flight);
    [[nodiscard]] cc::shared_async<cc::unit> diagnostics_settled_steps();

    /// Settles when no transfer actor holds outstanding work; one of `idle_completion`'s three steps.
    [[nodiscard]] cc::shared_async<cc::unit const> transfers_drained_completion();

    /// Hand the lowest outstanding targets to the backend when they changed since the last call.
    /// Called under the pending lock, which is what keeps successive arms in order.
    void rearm_completion_signal(cc::vector<pending_completion> const& pending);

    friend void impl::notify_transfer_drained(context& ctx);

    /// Whether a split forced by `cause` should warn now: warnings are on, and no split on this context named `cause` before.
    [[nodiscard]] bool claim_render_pass_split_warning(cc::string_view cause);
    friend class command_list;

    /// Keeps `layout` where `holds_array_binding` looks, while it lives, if it has an array binding at all.
    /// Every layout the context creates passes through here, from ctx.uncached.
    void note_array_layout(binding_group_layout_handle const& layout);

    /// Whether a layout created here and still alive has an array binding `name`, of textures or images where `is_texture` says so and of buffers or bytes otherwise.
    /// The lookup behind a by-name array declaration; it takes a lock and walks every such layout, so it runs only where an assert does.
    [[nodiscard]] bool holds_array_binding(cc::string_view name, bool is_texture);

    cc::mutex<cc::vector<pending_completion>> _pending_completions;
    std::unique_ptr<completion_signals> _completion_signals;

protected:
    // Reached by the lifetime scopes (`ctx.persistent.create_raw_buffer(...)`), which funnel here as friends.
    // The try_* virtuals below are the fallible core a backend implements; the public façades add the throwing flavor (see docs/error-handling.md).
    // A backend also implements the public pure virtuals above — submit / drop, the epoch surface, is_submission_complete — and usually overrides shutdown.
    friend class context_persistent_scope;
    friend class blas_slots;
    friend class context_transient_scope;
    friend class context_upload_scope;
    friend class context_download_scope;
    friend class impl::debug_windows;
    friend class context_stream_scope;
    friend class context_uncached_scope;
    friend class context_cached_scope;
    friend class context_metrics_scope;

    /// The backend's half of advance_epoch; the public one then counts the epoch and records the stats it closed.
    virtual void do_advance_epoch() = 0;

    /// The backend's half of blas_build_sizes_for, which every backend with ray tracing answers; the public one checks the inputs.
    [[nodiscard]] virtual blas_build_sizes query_blas_build_sizes(cc::span<blas_triangles const> geometries,
                                                                  accel_build_flags flags) const;
    [[nodiscard]] virtual blas_build_sizes query_blas_build_sizes(cc::span<blas_aabbs const> geometries,
                                                                  accel_build_flags flags) const;
    /// The backend's half of micromap_build_sizes_for, which every backend with opacity micromaps answers.
    [[nodiscard]] virtual micromap_build_sizes query_micromap_build_sizes(micromap_triangles const& triangles) const;

    /// Decodes the records still in flight and releases the windows.
    /// A backend calls it in its shutdown once the final epoch has retired, while its download path still runs.
    void release_debug_windows();

    // GPU metrics, reached through ctx.metrics.
    // Non-pure with a refusing default, so a backend that cannot answer needs no code at all and a caller gets a clean
    // error rather than a fabricated zero.
    [[nodiscard]] virtual cc::result<gpu_memory_usage> query_gpu_memory() const;
    [[nodiscard]] virtual cc::result<gpu_counters> read_gpu_counters() const;

    /// Blocks until `e`'s GPU work has finished, then retires.
    ///
    /// **Internal**, and no longer a caller's API: it is a wait per *resource* wherever a pool runs dry, which is the
    /// shape the amortization rule refuses.
    /// What a caller reaches for instead is `epoch_completion(e)`, `epochs_in_flight_completion` or `idle_completion`.
    /// A backend still needs it for ring back-pressure during recording, and implements it here.
    virtual void wait_for_epoch(epoch e) = 0;

    /// Blocks on the oldest in-flight epoch, then retires — the back-pressure primitive behind a ring that is full.
    /// Returns immediately if nothing is in flight; internal for the same reason as wait_for_epoch.
    virtual void wait_for_next_inflight_epoch() = 0;

    /// A backend's own retire sweep: reclaim everything owned by epochs the GPU has finished.
    /// The public process_completed_epochs() calls this and then settles the completion asyncs that came due, which is
    /// why the public one is not the virtual.
    virtual void retire_completed_epochs() = 0;

    /// The backend's half of `defer_until_retired`: queue `fn` behind the open epoch, in the list its retire sweep and
    /// its shutdown drain already run.
    /// Never called on a shut-down context.
    virtual void do_defer_until_retired(cc::unique_function<void()> fn) = 0;

    /// Blocks until every command list submitted so far has finished executing.
    /// The GPU half of drain_at_shutdown: it does NOT advance the epoch and does NOT drain the actors.
    virtual void block_until_submissions_complete() = 0;

    /// Blocks until every transfer actor has drained what it was given.
    ///
    /// The CPU half of drain_at_shutdown, and the half that makes it a DELIVERY guarantee: a readback the GPU has
    /// finished still has to be copied into the caller's destination, and only the actor does that.
    /// Pumping is not enough to observe it — an actor with a thread of its own reports no pumpable work while it is
    /// still busy — so a backend waits on its own outstanding-copy accounting here.
    virtual void block_until_transfers_drained() = 0;

    /// Whether every transfer actor has delivered what it was given — block_until_transfers_drained as a poll.
    /// Each drain it reads must report reaching zero through `impl::notify_transfer_drained`.
    [[nodiscard]] virtual bool are_transfers_drained() const = 0;

    /// The newest submission token handed out, or `not_submitted` when nothing has been submitted yet.
    [[nodiscard]] virtual submission_token last_issued_submission() = 0;

    /// Announces the lowest outstanding submission and epoch targets, zero where none waits.
    ///
    /// The backend arranges for `settle_due_completions()` to run once either is reached.
    /// It learns that from a thread it parks on its GPU signals (`sg::impl::completion_waiter`), or from its API's own completion callback.
    /// Called under a context lock whenever the targets change, lower or higher, so it must not block and must not call back into the context.
    /// Settling later, from anywhere, is fine.
    virtual void arm_completion_signal(u64 submission, u64 epoch) = 0;

    /// Push every node whose condition now holds, or fail every node once the device is lost.
    /// Safe from any thread, a transfer actor's and a GPU callback's included.
    /// A call that returns has pushed everything due, what another thread was settling at the same moment included.
    /// A push only enqueues the node's dependents, so no dependent runs inside this call.
    void settle_due_completions();

    /// `idle_completion`'s three steps as a blocking drain, for a backend's own shutdown.
    ///
    /// `never_block` is a promise about the caller's thread, and a backend that can park a thread still has to drain before its device goes.
    /// A backend that cannot wait never calls this.
    void drain_at_shutdown();

    /// Fails every completion still outstanding, so no dependent parks forever; idempotent.
    /// A backend calls it in shutdown after its final drain, once whatever observes its GPU signals has stopped.
    void stop_completion_signals();

    /// The fallible core behind the public create_command_list(): backends open a recording list here.
    /// Failure must be device loss, in which case mark_device_lost is called, or an internal bug.
    /// The public wrapper turns the former into a throw and the latter into a fatal.
    [[nodiscard]] virtual cc::result<std::unique_ptr<command_list>> try_create_command_list() = 0;

    /// Report a deferred error to the caller's next take_pending_errors().
    /// Backends call this from wherever they observe one — a device-removal notice, a validation callback, an async
    /// creation that settled as a failure.
    void report_device_error(device_error error);

    /// Marks the device permanently lost with a backend-provided reason; idempotent, the first reason sticks.
    /// Backends call this the moment they observe removal — a create failure, a bad submit signal, or a failed fence wait.
    /// They then raise sg::device_lost_exception at the public boundary.
    void mark_device_lost(cc::string reason);

    /// Streams `data` into `buffer` at `offset_in_bytes` on a dedicated copy queue, reached via ctx.upload.
    /// The implementation must hold the pin until the copy has consumed the bytes, and make a later command list that reads the buffer wait on the copy.
    /// Empty data must be a no-op — ctx.upload forwards it here unchecked.
    virtual void async_upload_bytes_to_buffer(raw_buffer_handle buffer,
                                              cc::pinned_data<byte const> data,
                                              isize offset_in_bytes) = 0;

    /// Streams tightly-packed `data` into one region of `texture` off the frame path, reached via ctx.upload.
    /// See libs/graphics/shaped-graphics/docs/concepts/upload.async.md.
    virtual void async_upload_bytes_to_texture(raw_texture_handle texture,
                                               cc::pinned_data<byte const> data,
                                               subresource_index const& subresource,
                                               texture_region const& region) = 0;

    /// Streams `size_in_bytes` from `buffer` at `offset_in_bytes` back to the host on a dedicated copy queue, reached via ctx.download.
    /// The implementation must make the read wait on the last command list that wrote the buffer, and a later command list that writes it wait on the read.
    /// Dropping the returned future must cancel the copy.
    /// A zero-size read must yield a ready, empty future — ctx.download forwards it here unchecked.
    [[nodiscard]] virtual bytes_future async_download_bytes_from_buffer(raw_buffer_handle buffer,
                                                                        isize offset_in_bytes,
                                                                        isize size_in_bytes) = 0;

    /// Streams one region of `texture` back to the host off the frame path, reached via ctx.download, as tightly-packed bytes.
    /// See libs/graphics/shaped-graphics/docs/concepts/download.async.md.
    [[nodiscard]] virtual bytes_future async_download_bytes_from_texture(raw_texture_handle texture,
                                                                         subresource_index const& subresource,
                                                                         texture_region const& region) = 0;

    // Streaming transfers, reached via ctx.stream — the weaker tier.
    //
    // The implementation must NOT give these the automatic command-list synchronization the async pair carries: a
    // streamed extent must cost a later reader nothing.
    // Keeping the destination's storage alive across the copy is still required, and must not go through the same
    // stamp, or the reader wait comes back with it.
    //
    // Every teardown path must settle the handle's completion node, cancellation included.
    // A manual async node nobody ever pushes parks its dependents for the process's lifetime.
    //
    // The sg layer has already resolved regions, bounds-checked, rejected empty work and validated `scope` against
    // the resource's usage flags, so a backend receives only real transfers.

    /// Streams `data` into `buffer` at `offset_in_bytes` on the copy queue, at the streaming tier.
    [[nodiscard]] virtual stream_upload_handle stream_bytes_to_buffer(raw_buffer_handle buffer,
                                                                      cc::pinned_data<byte const> data,
                                                                      isize offset_in_bytes,
                                                                      stream_scope scope) = 0;

    /// Streams tightly-packed `data` into one region of `texture` at the streaming tier.
    [[nodiscard]] virtual stream_upload_handle stream_bytes_to_texture(raw_texture_handle texture,
                                                                       cc::pinned_data<byte const> data,
                                                                       subresource_index const& subresource,
                                                                       texture_region const& region,
                                                                       stream_scope scope) = 0;

    /// Streams into `buffer` from a chunk source rather than one resident payload.
    /// The implementation polls the source on its copy actor thread and must never block on it: `not_yet` means
    /// pass this transfer over and fill the window with other work.
    [[nodiscard]] virtual stream_upload_handle stream_source_to_buffer(raw_buffer_handle buffer,
                                                                       std::unique_ptr<stream_source> source,
                                                                       isize offset_in_bytes,
                                                                       stream_scope scope) = 0;

    /// Streams into one region of `texture` from a chunk source; chunk offsets are row-aligned into the region.
    [[nodiscard]] virtual stream_upload_handle stream_source_to_texture(raw_texture_handle texture,
                                                                        std::unique_ptr<stream_source> source,
                                                                        subresource_index const& subresource,
                                                                        texture_region const& region,
                                                                        stream_scope scope) = 0;

    /// Streams `size_in_bytes` from `buffer` back to the host at the streaming tier.
    [[nodiscard]] virtual stream_download_handle stream_bytes_from_buffer(raw_buffer_handle buffer,
                                                                          isize offset_in_bytes,
                                                                          isize size_in_bytes,
                                                                          stream_scope scope) = 0;

    /// Streams one region of `texture` back to the host at the streaming tier.
    [[nodiscard]] virtual stream_download_handle stream_bytes_from_texture(raw_texture_handle texture,
                                                                           subresource_index const& subresource,
                                                                           texture_region const& region,
                                                                           stream_scope scope) = 0;

    /// Streams `size_in_bytes` from `buffer` into `sink` rather than into a resident destination.
    /// The implementation calls the sink on its copy actor thread, in the transfer's own chunk order, with spans
    /// pointing into the readback staging window — so it must neither block nor retain them.
    [[nodiscard]] virtual stream_download_handle stream_to_sink_from_buffer(raw_buffer_handle buffer,
                                                                            stream_sink sink,
                                                                            isize offset_in_bytes,
                                                                            isize size_in_bytes,
                                                                            stream_scope scope) = 0;

    /// Streams one region of `texture` into `sink`, a run of whole tightly-packed rows at a time.
    [[nodiscard]] virtual stream_download_handle stream_to_sink_from_texture(raw_texture_handle texture,
                                                                             stream_sink sink,
                                                                             subresource_index const& subresource,
                                                                             texture_region const& region,
                                                                             stream_scope scope) = 0;

    // Streaming scheduling knobs, reached via ctx.stream.
    // Defaults are no-ops so a backend without a streaming tier simply ignores them.

    /// Share of copied bytes streaming is owed, per direction (see ctx.stream.set_upload_ratio).
    virtual void set_stream_upload_ratio(float ratio) { (void)ratio; }
    virtual void set_stream_download_ratio(float ratio) { (void)ratio; }

    /// Priority gained per second waiting, per direction (see ctx.stream.set_upload_aging).
    virtual void set_stream_upload_aging(float per_second) { (void)per_second; }
    virtual void set_stream_download_aging(float per_second) { (void)per_second; }

    // Runtime transfer-resource resizing, reached via ctx.upload / ctx.download.
    // Each records a pending change applied at a later safe point — an epoch boundary, or the copy actor between windows — never synchronously here.
    // `bytes` must be > 0; the default no-op means a backend without the path ignores it.

    /// Resize the async-upload staging window (see ctx.upload.set_async_window_size).
    virtual void set_async_upload_window_bytes(isize bytes) { (void)bytes; }

    /// Resize the async-download staging window (see ctx.download.set_async_window_size).
    virtual void set_async_download_window_bytes(isize bytes) { (void)bytes; }

    /// Resize the inline-upload ring (see ctx.upload.set_inline_budget).
    virtual void set_inline_upload_budget(isize bytes) { (void)bytes; }

    /// Resize the inline-download (readback) ring (see ctx.download.set_budget).
    virtual void set_inline_download_budget(isize bytes) { (void)bytes; }

    /// Applies a pending `ctx.transient.set_budget()` at the current epoch boundary, draining in-flight epochs first, then resizing the transient heap.
    /// A backend calls this from advance_epoch once the new epoch is open.
    /// No-op if no budget change is pending.
    void apply_pending_transient_budget() { transient.apply_pending_budget_at_epoch_boundary(); }

    /// Drops the transient bump heap, which is device memory and must not outlive the device.
    /// A backend calls this from its shutdown, before it destroys the device.
    /// The base shutdown also calls it, which covers a backend that forgets — but by then the device may already be
    /// gone, so calling it at the right point is the backend's job.
    void release_transient_heap() { transient.release_heap_at_shutdown(); }

    /// Drops every cached binding-group layout, pipeline layout and pipeline.
    /// Same rule as the two above: they are device objects, and the cache outlives every caller that held one.
    void release_cached_pipelines();

    /// Allocates a GPU-resident buffer; size must be >= 0, and 0 is a valid empty buffer.
    /// `alloc` selects the backing memory (see allocation_info).
    [[nodiscard]] virtual cc::result<raw_buffer_handle> try_create_raw_buffer(isize size_in_bytes,
                                                                              buffer_usages usage,
                                                                              allocation_info const& alloc) = 0;

    /// Allocates a GPU-resident texture from a description; `alloc` selects the backing memory (see allocation_info).
    /// The raw, general create — the typed factories returning `texture<Traits>` (persistent.hh / transient.hh) layer on top of it.
    [[nodiscard]] virtual cc::result<raw_texture_handle> try_create_raw_texture(texture_description const& desc,
                                                                                allocation_info const& alloc) = 0;

    /// Allocates a GPU memory heap of `size_in_bytes` that placed resources sub-allocate into; size must be >= 0, and 0 is a valid empty heap.
    /// A heap is persistent — it outlives the resources placed in it — so it is reached through ctx.persistent.create_memory_heap.
    /// ctx.transient builds on it too: a transient buffer or texture is created with a heap-placed allocation_info picked by its per-epoch bump allocator.
    /// A backend that cannot place textures returns an error for a `textures` heap.
    [[nodiscard]] virtual cc::result<memory_heap_handle> try_create_memory_heap(isize size_in_bytes,
                                                                                memory_heap_contents contents) = 0;
    /// Asks the OS to evict other video memory before `heap`, which is this context's: the transient heaps', written and read every epoch.
    /// A hint, so a backend without one does nothing.
    virtual void keep_resident_longest(memory_heap const& heap) { (void)heap; }

    /// Allocates a dedicated persistent buffer in device memory the CPU writes through a lasting mapping, reached through ctx.persistent.create_rebar_buffer.
    /// Size must be >= 0, and an empty buffer has a null mapping.
    /// Only a backend that reports `sg::feature::rebar` overrides it.
    [[nodiscard]] virtual cc::result<rebar_allocation> try_create_rebar_buffer(isize size_in_bytes, buffer_usages usage);

    /// Allocates an empty partitioned_tlas, reached through ctx.persistent.create_partitioned_tlas.
    /// Only a backend that reports `sg::feature::partitioned_tlas` overrides it.
    [[nodiscard]] virtual cc::result<partitioned_tlas_handle> try_create_partitioned_tlas(
        partitioned_tlas_description const& desc);

    /// The GPU address a record names `blas` by, which only a blas_table hands out.
    /// Only a backend that reports `sg::feature::partitioned_tlas` or `gpu_written_tlas` overrides it.
    [[nodiscard]] virtual u64 blas_address_of(blas const& blas) const;

    /// The GPU address a record names `buffer` by, which only a buffer_table hands out.
    /// Only a backend that reports `sg::feature::clustered_geometry` overrides it.
    [[nodiscard]] virtual u64 buffer_address_of(raw_buffer const& buffer) const;

    /// Allocates an empty cluster pool, reached through ctx.persistent.create_cluster_pool.
    /// Only a backend that reports `sg::feature::clustered_geometry` overrides it.
    [[nodiscard]] virtual cc::result<cluster_pool_handle> try_create_cluster_pool(cluster_pool_description const& desc);

    // The bind-path creates carry an explicit lifetime_scope; buffers carry it inside allocation_info instead.
    // binding_group is a real per-scope descriptor allocation, so ctx.persistent / ctx.transient append the scope.
    // Layouts and pipelines are schemas / PSOs with no transient variant — ctx.uncached always passes persistent.

    /// Builds a binding_group_layout (one group's schema) from a shader's reflected bindings.
    /// Any sampler binding named in `static_samplers` is baked into the group layout; the others are dynamic.
    [[nodiscard]] virtual cc::result<binding_group_layout_handle> try_create_binding_group_layout(
        cc::span<binding const> bindings,
        cc::span<named_sampler const> static_samplers,
        lifetime_scope scope) = 0;

    /// Builds a pipeline_layout (the binding interface) from an ordered list of group layouts.
    [[nodiscard]] virtual cc::result<pipeline_layout_handle> try_create_pipeline_layout(
        pipeline_layout_description const& desc,
        lifetime_scope scope) = 0;

    /// Builds a compute_pipeline from a description (compute shader + pipeline layout).
    [[nodiscard]] virtual cc::result<compute_pipeline_handle> try_create_compute_pipeline(
        compute_pipeline_description const& desc,
        lifetime_scope scope) = 0;

    /// Builds a raster_pipeline from a description (vertex/fragment shaders + pipeline layout + state).
    [[nodiscard]] virtual cc::result<raster_pipeline_handle> try_create_raster_pipeline(
        raster_pipeline_description const& desc,
        lifetime_scope scope) = 0;

    /// The async twins of the two creates above, which the cached tier awaits.
    ///
    /// The default schedules the synchronous create as a node, so it runs wherever the node is picked up, which is what every backend with a blocking pipeline build wants.
    /// A backend whose API compiles pipelines asynchronously overrides these and settles the node from its callback.
    /// The description is copied, so everything it references — the compiled shaders above all — must outlive the returned async.
    [[nodiscard]] virtual cc::shared_async<compute_pipeline_handle> create_compute_pipeline_async(
        compute_pipeline_description const& desc,
        lifetime_scope scope);
    [[nodiscard]] virtual cc::shared_async<raster_pipeline_handle> create_raster_pipeline_async(
        raster_pipeline_description const& desc,
        lifetime_scope scope);

    /// Builds a raytracing_pipeline (a DXR state object) from a description (shaders + pipeline layout).
    [[nodiscard]] virtual cc::result<raytracing_pipeline_handle> try_create_raytracing_pipeline(
        raytracing_pipeline_description const& desc,
        lifetime_scope scope) = 0;

    /// Builds a raytracing_shader_table over a raytracing_pipeline (references its shader identifiers).
    [[nodiscard]] virtual cc::result<raytracing_shader_table_handle> try_create_raytracing_shader_table(
        raytracing_shader_table_description const& desc,
        lifetime_scope scope) = 0;

    /// Instantiates group `layout` with the given name→view bindings, validated against the layout.
    /// `samplers` supplies one dynamic sampler per non-static sampler binding.
    [[nodiscard]] virtual cc::result<binding_group_handle> try_create_binding_group(binding_group_layout_handle layout,
                                                                                    cc::span<named_view const> views,
                                                                                    cc::span<named_sampler const> samplers,
                                                                                    lifetime_scope scope) = 0;

    /// The same, keyed by layout slot rather than by binding name.
    /// A slot is a position in the layout's `bindings()`, so a caller holding one is expected to know it is
    /// talking to the layout it got it from — see sg::slotted_view.
    [[nodiscard]] virtual cc::result<binding_group_handle> try_create_binding_group(binding_group_layout_handle layout,
                                                                                    cc::span<slotted_view const> views,
                                                                                    cc::span<named_sampler const> samplers,
                                                                                    lifetime_scope scope) = 0;

    /// Builds a staging_binding_group over `layout` — a mutable descriptor image, fully vacant, that mints binding_groups on demand.
    /// `unbounded_capacity` is how many elements the layout's unbounded binding holds, and 0 where it has none; the
    /// persistent scope has judged the pair.
    /// `scope` must be persistent: a staging group exists to outlive the epoch that built it.
    [[nodiscard]] virtual cc::result<staging_binding_group_handle> try_create_staging_binding_group(
        binding_group_layout_handle layout,
        int unbounded_capacity,
        lifetime_scope scope) = 0;

    backend_kind _backend;
    thread_model _thread_model;
    bool _is_shut_down = false;

    // Fixed at construction; inline for the realistic one-or-two-format backends, but not capped.
    cc::small_vector<shader_format, 2> _accepted_shader_formats;

    // Filled by the backend during creation, from whatever the API tells it about the adapter it picked.
    adapter_info _adapter;

    // What ctx.metrics.stats() reads; a backend adds to it directly, and folds each list's counts in at submit.
    impl::stat_totals _stats;

    // What ctx.metrics.committed_memory() reads, where the backend counts it.
    std::shared_ptr<impl::committed_memory> _committed_memory = std::make_shared<impl::committed_memory>();
    bool _counts_committed_memory = false;

    // The reading the last advance_epoch recorded into cc::rec, which the next one differences against.
    sg::stats _recorded_stats;

    // See device_home; set from the thread model at construction, never changed afterwards.
    cc::async_scheduler* _device_home = nullptr;

    // The thread that created the context, which single_threaded binds calls to.
    cc::thread_id _creating_thread = cc::current_thread_id();

    // The portable floors a caller sizes against, raised by a backend that has actually measured them.
    device_limits _limits;

    // What take_pending_errors hands out.
    // Guarded: a backend may report from its own threads.
    cc::mutex<cc::vector<device_error>> _pending_errors;

    // What shaders write print and assert records into, which advance_epoch and the retire sweep drain.
    impl::debug_windows _debug_windows = impl::debug_windows(*this);

    // Sticky device-loss state (see is_device_lost), set once via mark_device_lost and never cleared.
    // Atomic because metal reports loss from a dispatch queue Apple owns.
    // _device_loss_claimed picks the one reporter that writes _device_loss_reason; _device_lost publishes it.
    cc::atomic<bool> _device_loss_claimed = false;
    cc::atomic<bool> _device_lost = false;
    cc::atomic<bool> _portability_checks = false;
    cc::atomic<polyfill_use> _mesh_polyfill = polyfill_use::where_missing;
    cc::atomic<polyfill_use> _geometry_polyfill = polyfill_use::never;
    cc::atomic<polyfill_use> _tessellation_polyfill = polyfill_use::never;
    cc::atomic<sg::geometry_polyfill_route> _geometry_polyfill_route = sg::geometry_polyfill_route::mesh;
    cc::atomic<bool> _hit_record_checks = CC_ASSERT_ENABLED != 0;
    cc::atomic<bool> _render_pass_split_warnings = true;

    // What live_resource counts; a texture or buffer outliving the context would release into freed memory.
    cc::atomic<isize> _live_resources = 0;

    // The split causes already warned about; command lists record on any thread.
    cc::mutex<cc::vector<cc::string>> _warned_split_causes;

    // The layouts with an array binding, for holds_array_binding; an expired one is dropped at the next note.
    cc::mutex<cc::vector<std::weak_ptr<binding_group_layout const>>> _array_layouts;
    cc::string _device_loss_reason;

    // Built-in pipeline/layout cache reached via ctx.cached.
    // Heap-held so the out-of-line dtor sees the complete type, and this central header need not pull in the cache's std::unordered_map.
    std::unique_ptr<pipeline_cache> _pipeline_cache;

    [[nodiscard]] pipeline_cache& pipeline_cache_ref();
};

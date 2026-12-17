# shaped-graphics cheat sheet

Graphics-API wrapper.
Namespace `sg`.
Depends on clean-core + typed-geometry.
Headers are included by full path from `src/`, and the tree is grouped by topic: `#include <shaped-graphics/<folder>/<name>.hh>`.
The folders are `barrier/ binding/ command_list/ compute/ context/ memory/ present/ query/ raster/ raytracing/ resource/ routine/`.
Only `fwd.hh`, `all.hh`, `types.hh`, `exceptions.hh` and `bytes_future.hh` sit at the root.
See the [readme](readme.md#file-organization) for what each folder holds.
Coming from Vulkan or Direct3D 12? [docs/migrate-from-vulkan.md](docs/migrate-from-vulkan.md) and [docs/migrate-from-d3d12.md](docs/migrate-from-d3d12.md) map their calls onto sg.

> **Scope note:** this sheet covers the surface that exists today.
> The sg core API and the **dx12** backend are real.
> The **vulkan** backend is real across the whole surface too, and runs the same tier-1 API suite dx12 does.
> A windowed swapchain needs the platform's development headers at build time, and reports the platform by name where they were missing.
> Format conventions live in [docs/guides/cheat-sheets.md](../../../docs/guides/cheat-sheets.md).

> **Error handling** (see [docs/error-handling.md](../../../docs/error-handling.md)): a resource create comes in two flavors.
> `create_*` returns the handle and raises a typed `sg::exception` on failure — one spelling, because exhaustion is not something a call site can act on.
> A `try_create_*` twin survives only where a caller demonstrably acts on the error: swapchains and windows (environment), and the pipeline surface sg's own cache builds on.
> `create_command_list()` is infallible — it returns the list, and throws only on device loss.
> Contract violations `CC_ASSERT`: a bad size, a missing usage, a null argument, a transient resource used past its epoch.
> Those are bugs, not runtime failures.
> Device loss is sticky — `is_device_lost()` / `device_loss_reason()` — and submit / advance / fence waits throw `sg::device_lost_exception`.

How to read this: each block leads with the include, then one symbol per line with a trailing comment giving the return type or intuition.

---

**Recording domain:** `sg` — each backend shadows it: `sg.dx12`, `sg.vulkan`.
Every `CC_LOG_*` and `CC_RECORD_*` site in this library is attributed to it; see [logging](../../base/clean-core/docs/logging.md).

## Core

The context, its handles and enums, errors, epochs, and the backends under them.

### Handles & types

```cpp
#include <shaped-graphics/fwd.hh>
sg::context_handle        // std::shared_ptr<sg::context>        — shared, long-lived driver
sg::raw_buffer_handle     // std::shared_ptr<sg::raw_buffer const>   — shared-immutable resource
sg::raw_texture_handle    // std::shared_ptr<sg::raw_texture const>  — shared-immutable resource
sg::swapchain_handle      // std::shared_ptr<sg::swapchain>          — MUTABLE per-frame present driver (acquire/present)
// command_list has NO handle: it's a move-only temporary — std::unique_ptr<sg::command_list>,
// passed around by reference (command_list&). record once, submit once, not reused.
sg::async_compiled_shader   // std::shared_ptr<cc::async<compiled_shader>>   — async compile result (try_value() -> compiled_shader_handle)
sg::async_compute_pipeline  // std::shared_ptr<cc::async<compute_pipeline_handle>> — async PSO build (blocking_get -> compute_pipeline_handle)
// layout acquires (group + pipeline) are SYNC (cheap) — no async_* typedef for them.
// these are async<T>, not the read-only async<T const>, so const lands at the read side (try_value yields the const *_handle).
```

### Enums

```cpp
#include <shaped-graphics/types.hh>
sg::backend_kind          // dx12, vulkan, metal, webgpu, opengl, webgl
sg::thread_model          // main_thread | single_threaded | multi_threaded — binds all but asyncs, layouts, samplers (docs/concepts/threading.md)
sg::buffer_usage          // ONE usage named by operation: copy_src/copy_dst/vertex_buffer/index_buffer/
                          //   constants_buffer/readonly_buffer/readwrite_buffer/indirect_command_buffer/
                          //   accel_structure_{storage,build_input}
                          //   (granularity set by Vulkan; DX12 typeless, Metal untyped — they consume a subset)
sg::buffer_usages         // cc::flags<buffer_usage> — the SET, which is what every API takes and reports
a | b                     // combine usages into a buffer_usages
usage.has(flag)           // bool — cc::flags members: has / has_any / has_all / without / is_empty
sg::present_mode          // vsync | immediate  (swapchain frame pacing — see the swapchain section)
```

### context — mutable driver / factory  (see docs/concepts/context.md)

```cpp
#include <shaped-graphics/context/context.hh>
ctx.backend()                                      // sg::backend_kind (coarse tag, not identity)
ctx.accepted_shader_formats()                      // span<shader_format const>, most-preferred first, never empty (dx12 -> dxil, vulkan -> spirv)
ctx.accepts_shader_format(f)                       // bool — hand this to slib's acquire(ctx) rather than assuming a format; see docs/shaders.md
ctx.supports(sg::feature::ray_query)               // bool — THE capability question; feature is deliberately coarse (see context/capabilities.hh)
                                                   //   ray_query | raytracing_pipeline | timestamp_query | headless_present | geometry_shader | tessellation_shader | mesh_shader | binding_arrays
                                                   //   | readwrite_image_formats (false on core webgpu: read_write storage only in r32 formats)
                                                   //   | float32_filtering (filter r32/rg32/rgba32_float) | extended_image_formats (storage beyond is_portable_image_format)
                                                   //   | readwrite_norm16_image_formats (read_write r16..rgba16 _unorm/_snorm; never webgpu/metal)
                                                   //   | norm16_filtering (filter r16..rgba16 _unorm/_snorm; never webgpu)
                                                   //   | early_depth_test (SGL's @early_depth_test on a pixel stage that writes memory or discards; never webgpu)
                                                   //   | clip_distances (SGL's @clip_distances field; vulkan with shaderClipDistance; not webgpu yet)
                                                   //   | unaligned_block_compression (false on webgpu and metal: a BC texture needs whole 4x4 blocks,
                                                   //     and create_texture THROWS on one that has not; desc.unaligned_block_error(supports) asks first)
                                                   //   | texture_compression_bc (BC1-BC7 textures; vulkan enables textureCompressionBC, metal on Apple-silicon Macs, webgpu with the adapter's feature)
                                                   //   | multisampled_array_textures (false on webgpu: no tex_2d_ms_array binding)
                                                   //   | primitive_index (a pixel shader's SV_PrimitiveID; vulkan needs geometryShader, false on webgpu)
                                                   //   | sample_rate_shading (per-sample pixel shading; vulkan needs sampleRateShading)
                                                   //   | wireframe_fill (fill_mode::wireframe; false on webgpu, vulkan needs fillModeNonSolid)
                                                   //   | independent_blend (color targets blending or masking writes differently; vulkan needs independentBlend)
                                                   //   | depth32_float_stencil8 (the one stencil format; webgpu needs depth32float-stencil8, vulkan asks per format)
                                                   //   | shader_f16 / shader_int16 (16-bit types in registers and buffers; dx12 Native16BitShaderOps, no int16 on webgpu;
                                                   //     vulkan grants them beside subgroups only with shaderSubgroupExtendedTypes)
                                                   //   | shader_int64 / shader_f64 (64-bit integers and doubles; dx12 Int64ShaderOps / DoublePrecisionFloatShaderOps,
                                                   //     vulkan shaderInt64 / shaderFloat64; metal has longs and no double, webgpu neither)
                                                   //   | shader_int64_atomics (atomic[long] in a buffer; dx12 Int64ShaderOps on SM 6.6,
                                                   //     vulkan shaderBufferInt64Atomics; none on metal or webgpu)
                                                   //   | shader_shared_int64_atomics (those in workgroup memory; dx12
                                                   //     AtomicInt64OnGroupSharedSupported, vulkan shaderSharedInt64Atomics)
                                                   //   | shader_int64_min_max_atomics (a buffer's ulong min and max alone; with
                                                   //     shader_int64_atomics everywhere, and on metal from Apple8, unverified)
                                                   //   | subgroups (wave / SIMD-group ops in compute and pixel; dx12 WaveOps, webgpu needs subgroups)
                                                   //   | device_coherence (globallycoherent / coherent(device); false on webgpu)
                                                   //   | image_atomics (atomics on r32 integer images; false on webgpu)
                                                   //   | first_instance (SGL's @first_instance, draw-uniform; false on webgpu, which has no builtin)
                                                   //   | opacity_micromap (a blas_triangles may name a micromap; vulkan with VK_EXT_opacity_micromap, dx12 with the Agility SDK's DXR 1.2)
                                                   //   | helper_lane_query (a pixel stage can tell a helper; SGL's strong
                                                   //     compare-exchange in a pixel stage needs it; false on webgpu)
                                                   //   | vertex_layer_output (a vertex stage picks the layer of an array target,
                                                   //     SGL's @layer; dx12 and vulkan ask the device, true on metal, false on webgpu)
                                                   //   | quad_control (SGL's quad_any / quad_all, helpers included; dx12 with wave ops,
                                                   //     vulkan with VK_KHR_shader_quad_control, true on metal; false on webgpu)
                                                   //   | multi_viewport (set_viewports past one, SGL's @viewport_index; dx12 with the
                                                   //     layer output, vulkan's multiViewport, true on metal; false on webgpu)
                                                   //   | view_instancing (one draw renders view_count views, view i into layer i;
                                                   //   | pixel_view_read_workaround (no capability: Intel dx12 needs a pixel stage to read the view; SGL's keep_view asks for it)
                                                   //   | nonuniform_atomic_workaround (no capability: Intel and AMD on dx12 and vulkan combine an atomic
                                                   //     at a nonuniform binding-array index wrongly, so SGL writes it around them; CHK-561)
                                                   //   | nonuniform_length_workaround (no capability: AMD's vulkan driver reads a nonuniform
                                                   //     element's length from another lane, so SGL asks it at uniform indices)
                                                   //   | float_round_trip_workaround (no capability: Mesa folds a float's round trip through a
                                                   //     narrower one, so SGL writes it where it cannot at .precise; EMIT-282)
                                                   //   | float3_table_workaround (no capability: NVIDIA's vulkan after 610.88 misplaces a whole
                                                   //     write of float3-then-scalar rows, so SGL's SPIR-V stores such a table a row at a time; EMIT-307)
                                                   //   | ray_query_load_workaround (no capability: AMD's dx12 hangs on nonuniform loads in branches
                                                   //     lanes take apart after a ray query, so SGL's DXIL reads them beside the branch)
                                                   //     SGL's @view_index; dx12's ViewInstancingTier, vulkan's multiview,
                                                   //     false on metal (amplification not wired yet) and webgpu)
                                                   //   | gpu_written_tlas (build_tlas takes accel.tlas_instance records a shader wrote; dx12, vulkan, metal)
                                                   //   | vertex_pipeline_stores (a vertex, geometry or tessellation stage writes
                                                   //     storage, which SGL's print and assert there need; vulkan's
                                                   //     vertexPipelineStoresAndAtomics, true on dx12 and metal, false on webgpu)
                                                   //   | ray_tracing_motion_blur (a tlas_instance or a blas_triangles moves over the frame; always emulated:
                                                   //     webgpu's polyfill, or dx12 and vulkan through a package's SOFTWARE_TRACE)
                                                   //   | float_atomic_add (a float atomic add in one instruction; vulkan with
                                                   //     VK_EXT_shader_atomic_float, true on metal, false on dx12 and webgpu;
                                                   //     slib asks SGL for the native add where it is true; no `require`)
                                                   //   | shader_execution_reordering (a raygen regroups by a hint; dx12 on the
                                                   //     Agility SDK's SM 6.9 beside RT pipelines, vulkan with a reordering
                                                   //     VK_EXT_ray_tracing_invocation_reorder; SGL's maybe_reorder asks it)
                                                   //   | float_specials (floats keep NaNs, infinities, signed zeros on request; vulkan
                                                   //     with shaderSignedZeroInfNanPreserveFloat32, true on dx12 and metal, false on webgpu;
                                                   //     a vulkan SGL entry point at @float(.specials) needs it)
                                                   //   | float_denormals (floats keep denormals on request; vulkan with
                                                   //     shaderDenormPreserveFloat32, true on dx12, false on metal and webgpu; @float(.ieee))
                                                   //   vulkan's geometry, tessellation, sample-rate and wireframe answers are the device features creation enabled
                                                   //   binding_arrays false (webgpu) = no count > 1 bindings, no staging_binding_group, no bindless_array
                                                   //   unbounded_binding_arrays (dx12 tier 3, vulkan's variable descriptor count) = a count 0 binding,
                                                   //     the layout's last, each binding_group sized by its views; no staging group or bindless_array over it
                                                   //   the per-scope bools (cmd.raytracing.is_supported(), cmd.query.is_supported(),
                                                   //   ctx.supports_headless_present()) all forward here, so there is one answer per question
ctx.supported_features()                           // sg::feature_set (cc::flags<feature>) — every feature supports() says yes to
ctx.missing_features(shader)                       // feature_set — what shader.required_features holds that this device lacks; empty when unknown
ctx.implementation_of(f)                           // sg::feature_implementation — absent (iff !supports(f)) | native | emulated
                                                   //   emulated = sg does it in software, correct and slower: only webgpu's ray_query today
                                                   //   a question about COST for picking an algorithm; a shader never branches on it
                                                   // ray tracing is TWO features: ray_query (a trace from any stage) and raytracing_pipeline
                                                   //   dx12: ray_query needs tier 1.1, the pipeline 1.0; vulkan: one probe for both;
                                                   //   metal: both; webgpu: ray_query only, emulated. cmd.raytracing.is_supported() = either
                                                   //   dx12_config::withhold_raytracing = a context reporting neither, for a test of the no-RT path
sg::to_string(f)  sg::feature_from_string(name)    // "ray_query" <-> feature::ray_query; sg::k_all_features lists them in enum order
ctx.limits()                                       // -> sg::device_limits const& — { max_binding_groups, max_sample_count }
                                                   //   FLOORS a portable caller sizes against, not the most the hardware could do
ctx.set_portability_checks(true)                   // refuse what WebGPU refuses: a buffer written and read in one dispatch / draw; off by default, costs every draw
ctx.set_mesh_polyfill(sg::polyfill_use::where_missing) // slib draws a mesh stage as compute + draw where the device has none (`always`: everywhere, `never`: refuse); `where_missing` by default
ctx.draws_mesh_polyfill()                          // bool — whether this backend draws a polyfilled pipeline at all (all but metal, which needs none)
desc.mesh_polyfill->launch_budget = 4096;          // the mesh workgroups a polyfilled draw launches at most where the GPU counts them and no `meshes = N` bounds them; an indirect draw's task workgroups too
ctx.set_geometry_polyfill(sg::polyfill_use::where_missing) // slib draws a geometry stage as compute + draw where the device has none; `never` by default, opt-in until measured
ctx.draws_geometry_polyfill()                      // bool — whether this backend draws a polyfilled geometry stage (metal and webgpu)
ctx.set_geometry_polyfill_route(sg::geometry_polyfill_route::compute) // `mesh` by default: one mesh draw where the device has mesh shaders, else compute
ctx.set_tessellation_polyfill(sg::polyfill_use::where_missing) // slib draws tessellation by D3D's tessellator in compute where the device has none; `never` by default
ctx.draws_tessellation_polyfill()                  // bool — whether this backend draws polyfilled tessellation (metal so far)
ctx.set_hit_record_checks(bool)                    // dispatch_rays checks the hit records each tlas instance reaches; default = CC_ASSERT_ENABLED (see dispatch_rays)
ctx.threading()                                    // sg::thread_model — which ops are concurrency-safe
ctx.is_on_device_thread()                          // -> bool; may this thread make a bound call (always true under multi_threaded)
ctx.device_home()                                  // cc::async_scheduler* — where sg's asyncs move before touching the device; main under main_thread
ctx.metrics.adapter()                              // sg::adapter_info const& — { name, vendor_id, device_id, driver_version, driver_name, driver_info, release, luid, is_software }, fixed at creation
ctx.metrics.adapter().driver_name                  // cc::string — vulkan's driverName ("radv", "NVIDIA"); empty on dx12, metal, webgpu
ctx.metrics.adapter().driver_info                  // cc::string — vulkan's driverInfo ("Mesa 26.2.0-devel (git-…)"); free text, match a prefix, never parse
ctx.metrics.adapter().release                      // optional<sg::driver_release> — { major, minor }, ordered: NVIDIA's 621.47 on dx12 and vulkan alike; absent elsewhere = unknown, never old
ctx.metrics.adapter().luid                         // optional<u64> — the GPU's id across dx12, vulkan and XR runtimes; Windows only, never persist it
                                                   // driver_version is OPAQUE: compare for equality, never parse. Empty = unknown. Key any driver-produced blob on this
ctx.metrics.adapter().dedicated_video_memory_bytes // optional<i64> — what the BOARD has; 0 is real on an integrated GPU
ctx.metrics.query_gpu_memory()                     // result<gpu_memory_usage> — { budget_bytes, current_usage_bytes }
                                                   //   the budget is what THIS PROCESS may use now and shrinks as others take memory
                                                   //   NOT the same scale as the board size — dividing one by the other is the classic wrong dashboard
ctx.metrics.committed_memory()                     // optional<i64> — device-local bytes held now in committed resources and heaps
                                                   //   one atomic load; a placed resource counts in its heap; none where the backend does not count (dx12 does)
ctx.metrics.read_gpu_counters()                    // result<gpu_counters> — monotone busy_secs per engine class
sg::gpu_load_sampler s(ctx); s.sample();           // result<gpu_load> — total is the BUSIEST engine, not the sum
                                                   //   Windows reads the GPU Engine perf counters; elsewhere it refuses
                                                   //   see docs/concepts/gpu-metrics.md
auto const d = ctx.metrics.stats() - before;       // sg::stats — monotone i64 totals per sg::stat; subtract two readings for "per frame"
d[sg::stat::buffer_barriers]; d.is_counted(s)      //   an uncounted stat reads 0 — webgpu sees no barriers, metal no layout transitions
d[sg::stat::blas_builds] / d[sg::stat::tlas_builds] //   acceleration structures built, counted at the facade on every backend
                                                   //   a list counts at its SUBMIT, a transfer at its ENQUEUE; see docs/concepts/metrics.md
ctx.is_device_lost() / ctx.device_loss_reason()    // bool / string_view — sticky device-lost status (see Error handling above)
                                                   //   the reason carries DRED's breadcrumbs + page fault when dx12_config::enable_dred was set BEFORE device creation
ctx.create_command_list()                          // -> std::unique_ptr<command_list> (already recording); infallible (throws only on device loss)
ctx.create_swapchain(swapchain_description = {})   // -> swapchain_handle (throws sg::swapchain_creation_exception / device_lost); see the swapchain section
ctx.try_create_swapchain(swapchain_description = {})  // -> cc::result<swapchain_handle>  (fallible twin)
// PREFER the typed factories below (create_buffer<T> / create_texture_2d) — raw_* is the byte-level escape hatch.
// PREFER create_buffer_from_data / _from_pod / _from_bytes over create_buffer + an upload, for a buffer that starts filled.
// PREFER ctx.transient for anything sized by the current frame; ctx.persistent only for what outlives it.
ctx.persistent.create_raw_buffer(size, usage, alloc={})     // -> raw_buffer_handle  (throws sg::allocation_exception; size>=0, 0 = empty, no alloc)
                                                   //   resource creation lives on the lifetime scope (sg::context_persistent_scope)
                                                   //   alloc defaults to dedicated; pass a placed allocation_info (from a heap) to sub-allocate
ctx.persistent.create_memory_heap(size, contents=buffers)  // -> memory_heap_handle  (heap of buffers OR textures placed resources sub-allocate into)
heap->memory_requirements_for_texture(desc)        // -> memory_requirements  (.placeable false: create it dedicated); + acquire_allocation_for_texture(desc, offset)
ctx.transient.create_raw_buffer(size, usage)       // -> raw_buffer_handle  per-epoch scratch (bump-reset heap); expires at advance_epoch (+ try_ twin)
ctx.transient.set_budget(size)                     // void — transient BUFFER heap budget; the next advance_epoch drops the heap, never waits; default 128 MiB
//   what fell past it: ctx.metrics.stats()[sg::stat::transient_buffer_overflow_bytes] (and _texture_), each a dedicated allocation; grow the budget until none
ctx.transient.set_texture_budget(size)             // void — the same for the transient TEXTURE heap; default 256 MiB (a placed transient texture starts undefined)
sg::context_transient_scope::default_budget_bytes  // isize — that 128 MiB default, e.g. for a test putting it back
ctx.transient.create_binding_group(layout, views)  // -> binding_group_handle  transient (ring-allocated) group; expires with its epoch (+ try_ twin)
                                                   //   using any transient resource past its epoch is a hard error (asserts)
ctx.upload.bytes_to_buffer(buf, cc::pinned_data<byte const>, offset_in_bytes=0)  // void — ASYNC stream host bytes into buf on the copy queue (needs copy_dst); fire-and-forget, pin holds the bytes; later lists reading buf auto-wait; empty = no-op
ctx.upload.data_to_buffer(buf, cc::pinned_data<T const>, offset_in_elements=0)   // void — typed convenience; re-views the SAME pin as bytes (no copy). offset in ELEMENTS of T. build the pin with cc::make_pinned_data / cc::as_pinned_data
                                                   //   buf may be a raw_buffer_handle OR a buffer<T> — pass the typed buffer and T is deduced (no .raw())
ctx.upload.bytes_to_texture(tex, cc::pinned_data<byte const>, subresource={}, region={})  // void — ASYNC upload tightly-packed pixels into one texture (sub)region (needs copy_dst); later lists reading tex auto-wait
ctx.upload.set_async_window_size(bytes)            // void — resize the async staging window (x3 buffered); copy actor adopts it between windows; dx12 default 16 MiB
ctx.upload.set_inline_budget(bytes)                // void — resize the inline (cmd.upload) ring; applied at the next advance_epoch; 16 MiB default
//   Over-budget does NOT fail: a transfer the ring cannot hold is staged in a one-off buffer, warning once per epoch
ctx.download.bytes_from_buffer(buf, offset_in_bytes, size)    // -> sg::bytes_future — ASYNC read buf back on the copy queue (needs copy_src); read auto-waits on the last writer, a later writer auto-waits on the read; drop the future to cancel; size 0 = ready empty future
ctx.download.data_from_buffer<T>(buf, off_in_elements, count) // -> sg::data_future<T>; offset AND count in ELEMENTS of T. See bytes_from_buffer
ctx.download.data_from_buffer(typed_buf[, off, count])        // -> sg::data_future<T> — T deduced from buffer<T>; no args past the buffer = whole buffer
ctx.download.bytes_from_texture(tex, subresource={}, region={}) // -> sg::bytes_future — ASYNC read one texture (sub)region back (needs copy_src), tightly packed
ctx.download.set_async_window_size(bytes)          // void — resize the async readback staging window (x3 buffered); copy actor adopts it between windows; dx12 default 16 MiB
ctx.download.set_budget(bytes)                      // void — resize the inline (cmd.download) readback ring; applied at the next advance_epoch (drains the readback actor); 16 MiB default

// ctx.stream — the WEAKER tier (see docs/concepts/streaming.md). No automatic sync: the streamed extent is YOURS
// ALONE until the handle settles, and a list touching it must be SUBMITTED after you observed that.
ctx.stream.bytes_to_buffer(buf, pinned, offset=0, scope=resource)   // -> sg::stream_upload_handle (needs copy_dst)
ctx.stream.data_to_buffer(typed_buf, pinned, off_in_elements=0, scope=resource) // -> same; T from buffer<T>
ctx.stream.bytes_to_texture(tex, pinned, subresource={}, region={}, scope=resource)   // -> sg::stream_upload_handle
ctx.stream.bytes_from_buffer(buf, offset, size, scope=resource)     // -> sg::stream_download_handle (needs copy_src)
ctx.stream.data_from_buffer<T>(typed_buf, off_in_elements, count, scope=resource)     // -> same
ctx.stream.bytes_from_texture(tex, subresource={}, region={}, scope=resource)         // -> sg::stream_download_handle
ctx.stream.from_source_to_buffer(buf, std::unique_ptr<sg::stream_source>, offset=0, scope=resource)  // -> handle
ctx.stream.from_source_to_texture(tex, source, subresource={}, region={}, scope=resource)             // -> handle
ctx.stream.to_sink_from_buffer(buf, sg::stream_sink, offset, size, scope=resource)     // -> handle, NO future
ctx.stream.to_sink_from_texture(tex, sink, subresource={}, region={}, scope=resource)  // -> handle, NO future
// sg::stream_sink = cc::unique_function<bool(cc::span<byte const> bytes, isize offset)>
//   actor thread; MUST NOT BLOCK and MUST NOT RETAIN the span (it points into the recycled staging window)
//   chunks of ONE transfer arrive in order (textures: whole tightly-packed rows); false fails the transfer
// sg::stream_source: try_next_chunk() -> sg::stream_poll {status, chunk{pinned_data, offset}}
//   status: ready | not_yet (passed over, NOT spun on) | done | failed (settles on the error channel)
//   POLLED ON THE COPY ACTOR THREAD — must not block. set_waker(f): call f when a not_yet becomes answerable.
//   total_size_hint() -> i64, < 0 = unknown. Texture chunk offsets must be ROW-aligned.
sg::make_pinned_stream_source(pinned, offset=0)  // the default: one always-ready chunk (what bytes_to_* builds)
// sg::stream_scope::resource (free everywhere) | subresource (texture_usage::allow_subresource_stream)
//                  | region (buffer_usage/texture_usage::allow_region_stream — NOT free: see the doc)
ctx.stream.set_upload_ratio(f) / set_download_ratio(f)   // void — share of copied bytes streaming is OWED; default 0.1
ctx.stream.set_upload_aging(f) / set_download_aging(f)   // void — priority += f * seconds_waiting; default 0 = off

h.completion()          // -> cc::shared_async<cc::unit const> — THE completion signal; chain off it without blocking
h.is_settled() / h.is_complete()  // bool — settled (delivered OR cancelled) / actually delivered
h.progress()            // -> sg::stream_progress {i64 bytes_done; cc::optional<i64> total_hint}  (hint, never a test)
h.set_priority(i32) / h.priority()  // reordered against other streams; takes effect within ~one window; any thread
h.cancel()              // stops it being served; recorded chunks still run. DROPPING THE HANDLE CANCELS TOO
h.promote_to_async()    // ADDITIVE: keeps the handle. every stream is waited on anyway; this says the wait is INTENDED, so it stops warning
dl.future()             // stream_download_handle only -> sg::bytes_future, independent of the handle's lifetime
ctx.submit_command_list(std::move(cmd))            // -> submission_token — consumes cmd (submit once; same epoch it opened in); throws sg::device_lost_exception on device loss
ctx.submit_command_list_and_present(sc, std::move(cmd)) // -> submission_token — THE present path: folds the swapchain back-buffer's present-layout transition into cmd, submits, then presents (see swapchain)
ctx.drop_command_list(std::move(cmd))              // void — consumes cmd; explicit discard (same epoch). NB a list left to leave
                                                   //   scope un-consumed auto-drops itself but PRINTS A WARNING — submit or drop it explicitly
ctx.shutdown()                                     // void — release backend state; virtual; idempotent; auto-run by backend dtor
ctx.is_shut_down()                                 // bool
// invariant: a context must OUTLIVE every command list & buffer it created (must be shut down before dtor)
// you never call sg::create_context — there is none. each backend library provides the factory:
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
// SC_GPU=intel|amd|nvidia|<name substring>  every hardware dx12 and vulkan context of the process on that GPU; none matching fails, never falls back
sg::create_vulkan_context(vulkan_config = {})      // -> cc::result<context_handle>
// vulkan_config { bool enable_validation_layers=false; bool prefer_software_device=false; }  (independent flags)
// vulkan_config { adapter_luid  (optional<u64>; in place of sg's ranking, fails rather than falling back)
//                 correct_anisotropic_lod=true  (anisotropic samplers pick dx12's level; off only to measure the driver) }
sg::enumerate_vulkan_adapters()                    // -> cc::vector<adapter_info>; every device with a graphics queue, no device created
//   vulkan_config { bool capture_driver_statistics=false; }   VK_KHR_pipeline_executable_properties: each compute and raster pipeline keeps what the driver reports of it
//   vulkan_config { bool capture_driver_representations=false; }   the driver's forms of each pipeline's code too, AMD's ISA among them; implies the statistics
//   vulkan_config { bool native_spirv=true; }   SGL shaders take SGL's own SPIR-V where it lowers them, DXC's elsewhere; false is the text route; ctx.prefers_native_spirv()
//   dx12_config { bool native_dxil=true; }     SGL shaders take SGL's own DXIL where it lowers them, DXC's elsewhere; false is the text route; ctx.prefers_native_dxil()
//   dx12_config / vulkan_config { sg::builder_warmup builder_warmup=automatic; }   (or always / never; SC_SG_AS_WARMUP=on|off overrides automatic)
//     the first hardware-trace sign (a tlas binding, an RT pipeline, a build-input buffer) records a throwaway BLAS on a thread of
//     its own, on Intel by default: its driver compiles the BVH builder at a process's first build, ~18 s once per exe name
//     GOTCHA: the context joins that thread at shutdown, so a short process that asked for ray tracing waits for the compile there
// created to someone else's spec (an XR runtime's): MOVE-ONLY once a hook is set
//   vulkan_config { extra_instance_extensions / extra_device_extensions  (cc::vector<cc::string>; a missing one fails creation, naming it)
//                   create_instance(info, out) / create_device(phys, info, out)  (in place of vkCreate*; the context owns and destroys the result)
//                   choose_physical_device(instance)  (in place of sg's ranking; the choice still has to meet sg's floor) }
// vulkan::required_api_version                    // the version every context is created at — what a runtime's version range is checked against
// vk_ctx.instance() / physical_device() / device() / queue() / queue_family_index()  // the native objects, for another API to name
//   GOTCHA: the queue is externally synchronized — anything else submitting to it (an XR runtime) holds vk_ctx.queue_guard()
vk_ctx.wrap_vulkan_texture(VkImage, desc, layout)  // -> result<vulkan_texture_handle> over a foreign image (an XR swapchain image)
//   `layout` is where the image IS now (undefined = sg moves it out of UNDEFINED); sg never destroys the image;
//   hand it back with cmd.ensure_layout(tex, layout) — sg leaves it where the last list did; desc is trusted, not checked
#include <shaped-graphics/backends/webgpu/webgpu_context.hh>   // wasm + SC_WASM_WEBGPU only
co_await sg::request_webgpu_context(webgpu_config = {})  // -> context_handle; any thread (it requests on main); FAILS without WebGPU / adapter
sg::create_webgpu_context(WGPUDevice, webgpu_config = {}) // -> cc::result<context_handle> over a device someone else requested; main only
// webgpu: ctx.execution() == never_block, main_thread, accepts wgsl only; asyncs + layouts from any thread, the rest on main
//   (a test body making bound calls asks for main_thread). See backends/webgpu/readme.md
#include <shaped-graphics/backends/dx12/dx12_context.hh>
sg::create_dx12_context(dx12_config = {})          // -> cc::result<context_handle>
// dx12_config { activate_global_debug_layer=false; adapter=hardware (or warp / hardware_or_warp; SC_DX12_ADAPTER=warp hides hardware process-wide, =hardware hides WARP — every Microsoft-vendor adapter, flagged or not —, =none hides both); upload_ring_bytes/download_ring_bytes/async_{upload,download}_window_bytes=16 MiB; descriptor+sampler heap sizing }
// dx12_config { adapter_luid  (optional<u64>; overrides `adapter`, fails rather than falling back; SC_DX12_ADAPTER still hides it)
//               minimum_feature_level=11_0  (a runtime may demand more, never less) }
sg::enumerate_dx12_adapters()                      // -> cc::vector<adapter_info>; every FL 11_0 adapter, WARP included; pass .luid to adapter_luid
#include <shaped-graphics/backends/dx12/dx12_runtime.hh>  // ONE D3D12 runtime per process, settled by its first use
dx12::choose_d3d12_runtime(d3d12_runtime::system)  // before any device; wins over SC_DX12_RUNTIME=system|agility; default agility where fetched, system on an Intel GPU
dx12::requested_d3d12_runtime() / runs_agility_runtime()  // what was asked for / whether the Agility SDK actually loaded
// GOTCHA: on Intel, the Agility SDK's device factory alone costs the process every shader cache hit, vulkan's included
// dx12_ctx.device() / queue()                     // ID3D12Device* / ID3D12CommandQueue*, owned by the context
dx12_ctx.wrap_dx12_texture(ID3D12Resource*, desc)  // -> result<dx12_texture_handle>; refuses a shape or flag mismatch
//   GOTCHA: only a resource in COMMON at every submit — sg's enhanced barriers meet a legacy state nowhere else, so an
//   OpenXR D3D12 image (legacy RENDER_TARGET) is filled from a dx12_native_scope with legacy ResourceBarrier calls instead
#include <shaped-graphics/backends/metal/metal_context.hh>   // Apple only
metal_ctx.wrap_metal_texture(MTL::Texture*, desc)  // -> result<metal_texture_handle>; retains it, so the owner may release at once
//   refuses a shape, a usage it lacks, or a format other than its own (unless it allows pixel-format views); no layouts to hand back
// GOTCHA: activate_global_debug_layer is PROCESS-wide and one-way, unlike vulkan's per-instance enable_validation_layers.
//   false = 'this context does not ask for it', NOT 'this context is unvalidated' — nothing ever deactivates it.
//   it must be activated before the process's FIRST device: a later activation is refused, because performing it
//   resets the adapter on some NVIDIA drivers (DXGI_ERROR_DEVICE_RESET on a healthy GPU). ask on the first context.
// create errors on environment failure (no adapter, device refused); misuse asserts
```

```cpp
#include <shaped-graphics/context/known_issues.hh>   // driver bugs docs/bugs-external reproduces, as sg recognizes them
sg::known_issue_affecting(ctx, "<id>")            // known_issue const* — the entry when it affects ctx, else nullptr; an unknown id asserts
sg::known_issues()                                 // span<known_issue const> — every entry: { id, symptom, affects(ctx) }
if (auto const* issue = sg::known_issue_affecting(ctx, "radv-aco-scheduler-wrong-bc7-indices"))
    nx::skip_known_issue(issue->id, issue->symptom); // how a test skips for one; `dev.py test --known-issues` tries it anyway
```

### exceptions — thrown by the create_* façades + submit/advance  (see docs/error-handling.md)

```cpp
#include <shaped-graphics/exceptions.hh>
sg::exception                    // base, a cc::exception; .message() -> cc::string_view. catch this for "any sg failure"
sg::device_lost_exception        // device lost (sticky); .reason(). from submit/advance/fence waits + throwing creates
sg::allocation_exception         // resource/heap OOM or exhaustion; .size_in_bytes()
sg::pipeline_creation_exception  // binding_group_layout / pipeline_layout / compute|raster|raytracing pipeline build failure; .entry_point()
sg::binding_group_exception      // binding_group wiring error (unknown/missing binding, kind mismatch) or descriptor exhaustion
sg::swapchain_creation_exception // create_swapchain failure (bad window / format / DXGI error)
// create_*, submit and advance raise these; the remaining try_create_* (swapchain, window, pipelines) never throw
// and ctx.take_pending_errors() carries what a backend could only report after the call (see epochs)
```

### epochs — frame-level GPU lifetime + CPU↔GPU sync  (see docs/concepts/epochs.md)

```cpp
#include <shaped-graphics/fwd.hh>
sg::epoch                 // enum class : u64 — invalid=0, first=10000; monotonic frame token + fence value
sg::submission_token      // enum class : u64 — invalid=0, first=30000, not_submitted=~0; per-command-list token
ctx.current_epoch()                     // sg::epoch — epoch new work records into
ctx.completed_epoch()                   // sg::epoch — latest fully-finished epoch (reclaimable)
ctx.advance_epoch()                     // void — close current epoch, open next. NEVER waits; bound the depth below
// SC_SG_CAPTURE=renderdoc|pix captures the epoch the n-th advance opens (SC_SG_CAPTURE_EPOCH, default 1) into SC_SG_CAPTURE_FILE;
//   no code change, headless too; docs/concepts/gpu-capture.md, and tools/gpu-capture/debug-pixel.py reads a .rdc back
// SC_SG_NATIVE_DEBUG_INFO=none|lines|full overrides dx12_config / vulkan_config::native_debug_info: what SGL's own binaries carry of the source
ctx.process_completed_epochs()          // void — retire finished epochs (free resources, run finalizers)
ctx.defer_until_retired(fn)             // void — run fn once the GPU is done with every epoch up to the current one;
                                        //   never inline (except past shutdown), in registration order, and before the
                                        //   device goes at shutdown. For foreign state sg cannot see (a vendor SDK's handle)
ctx.is_submission_complete(token)       // bool — has that one command list finished?
ctx.take_pending_errors()               // -> cc::vector<sg::device_error> — failures that arrived AFTER their call:
                                        //   device_lost | creation_failed | validation. Drain once a frame; entries
                                        //   accumulate until taken. Device loss lands here too, so draining this
                                        //   means never polling is_device_lost().
ctx.in_flight_epoch_count()             // int — epochs advanced past but not yet retired; the depth a throttle bounds
ctx.try_advance_epoch(allowed_in_flight) // bool — advance only if that leaves <= N in flight; DECLINES instead of waiting

// Every "has it finished?" question, without stopping a thread — sg has no blocking spelling at all. A node for something already done comes back READY,
// and asking twice for the same target hands back the SAME node. They settle on the backend's own GPU signal —
// nobody sweeps, advances or waits for them — and as an error once the device is lost or the context shuts down.
// Threads off: no waiter exists, so a pump sweep settles them, parking only on work the GPU already has.
ctx.epoch_completion(e)                 // -> cc::shared_async<cc::unit const>  — settles when e's GPU work is done
ctx.submission_completion(token)        // -> the same, for one command list; not_submitted never settles
co_await ctx.idle_completion();         // submissions done, every transfer actor drained, every epoch retired. COLD;
                                        //   retires as it goes, so never await it while another thread advances.
                                        //   A bytes_future SUBMITTED before it is delivered once it settles; one still
                                        //   in an unsubmitted list is yours to submit.
co_await ctx.epochs_in_flight_completion(N); // the PER-FRAME back-pressure: settles once <= N are in flight
co_await ctx.diagnostics_settled();     // every shader print / failed assert written so far is decoded and logged;
                                        //   closes the recording epoch if a shader wrote records in it; ready at once
                                        //   when nothing is due. The test drivers await it as each test's last step
                                        //   (nx::invocation_options::finish_each), so an assert fails ITS test.
// a synchronous caller that may block does so itself: cc::async_blocking_get(ctx.idle_completion())
future.completion() / timestamp.completion()  // -> the same, for a download and for a GPU timestamp

ctx.execution()                         // sg::execution_model — may_block | never_block; a BACKEND fact, not a knob
                                        //   (dx12_config / vulkan_config::execution report never_block, for tests only)
// command lists cannot span epochs (submit/drop in the epoch opened in — CC_ASSERT-enforced)
// on multi_threaded backends: create/submit/drop, process_completed_epochs and the completion queries are all
//   concurrency-safe (any thread); only advancing and shutdown must be externally synchronized
cmd.created_in_epoch()                  // sg::epoch — the epoch this command list was opened in
cmd.context()                           // sg::context& — the context that created the list (outlives it); reach it without threading ctx separately
buf->add_finalizer([]{ ... })           // void — runs after the GPU handle is freed AND no longer in flight
```

### backends — subclass the abstract sg types

```cpp
// context/command_list/buffer are abstract; backends derive directly (no separate bridge layer):
sg::backend::dx12::dx12_context   : sg::context        // + dx12_command_list, dx12_buffer
sg::backend::vulkan::vulkan_context : sg::context      // + vulkan_command_list, vulkan_buffer
// creation: sg::create_dx12_context / sg::create_vulkan_context  (declared in the backend headers)
// backend-typed API (no downcasts when you hold the concrete context):
dctx.create_dx12_buffer(size, usage)      // -> cc::result<dx12_buffer_handle>  (shared_ptr<dx12_buffer const>)
dctx.create_dx12_command_list()           // -> cc::result<std::unique_ptr<dx12_command_list>>
// the sg::context virtuals are thin forwarders to these backend-typed methods
// escape hatch: dynamic_cast<sg::backend::vulkan::vulkan_context*>(ctx.get()) — "here be dragons"

// foreign code recording onto an sg list (a vendor SDK, a capture tool) — dx12 and metal, see docs/concepts/barriers.md
#include <shaped-graphics/backends/dx12/dx12_native_scope.hh>
auto const native = sg::backend::dx12::dx12_native_scope::open(cmd,   // -> dx12_native_scope (RAII; no rendering scope open)
    {{.texture = tex, .access = sg::access_flag::shader_write, .stages = sg::pipeline_stage_flag::compute}},
    {{.buffer = buf, .access = sg::access_flag::shader_read}});
native.list() / native.device()        // -> ID3D12GraphicsCommandList* / ID3D12Device*
native.resource(tex)                   // -> ID3D12Resource*; ASSERTS on a handle the scope did not declare
// open transitions each declared resource and records that as its state; ~scope forgets the list's bind state
// sg never rebinds by itself: bind a pipeline again before the next draw or dispatch — one that does not ASSERTS
// under-declaring corrupts the tracker: declare everything the foreign call touches, and nothing it does not

// the Metal twin — foreign encoders meet sg's at a fence, see docs/concepts/barriers.md
#include <shaped-graphics/backends/metal/metal_native_scope.hh>
auto const native = sg::backend::metal::metal_native_scope::open(cmd, textures, buffers); // -> metal_native_scope (RAII)
native.command_buffer() / native.device() / native.compiler()  // -> MTL4::CommandBuffer* / MTL::Device* / MTL4::Compiler*
native.fence()                         // -> MTL::Fence*: the foreign work MUST wait for it first and update it last
native.texture(tex) / native.buffer(buf)  // -> MTL::Texture* / MTL::Buffer*; ASSERTS on a handle the scope did not declare
// MetalFX: set the effect's `fence` to native.fence() and it does both halves itself
// record no sg work while the scope is alive — an sg encoder opened inside it ASSERTS; let the scope go first
```

## Recording Work

Command lists, timestamps, readbacks and reusable routines.

### command_list — records GPU work  (abstract)  · [concept](docs/concepts/command-recording.md)

```cpp
#include <shaped-graphics/command_list/command_list.hh>
// abstract; a backend subclasses it (protected ctor). obtained via ctx.create_command_list()
// -> std::unique_ptr; passed by reference (command_list&). record once; submit OR drop it once,
// explicitly, in the epoch it opened in (not reused). Leaving it to go out of scope auto-drops it + warns.
cmd.upload.bytes_to_buffer(buf, bytes, offset_in_bytes=0)     // void — stage host bytes into buf (needs copy_dst); empty = no-op
cmd.upload.data_to_buffer(buf, range, offset_in_elements=0)   // void — typed convenience (trivially-copyable contiguous range); offset in ELEMENTS
cmd.upload.pod_to_buffer(buf, value, offset_in_elements=0)    // void — single trivially-copyable value; offset in ELEMENTS of T (bytes_to_buffer is the fractional-offset escape hatch)
                                                              //   PREFER passing a buffer<T> as `buf`: the data param is then span<T const> and value is T — one T, no static_assert needed. .raw() in a transfer call = a missing overload
                                                              //   (typed form takes span<T const>, so vector / C array / {1,2,3} all convert; only the raw form accepts any contiguous_range)
cmd.upload.bytes_to_texture(tex, bytes, subresource={}, region={})  // void — inline upload tightly-packed pixels into one texture (sub)region (needs copy_dst); drives the copy_dst layout barrier; visible to later cmds in the list
                                                              //   ASSERTS on a subresource an OPEN rendering scope draws into (record it before render_to, or after the scope) — another mip or slice is fine; same for cmd.download.bytes_from_texture
cmd.download.bytes_from_buffer(buf, offset_in_bytes, size)    // -> sg::bytes_future (needs copy_src); size 0 = ready empty future
cmd.download.data_from_buffer<T>(buf, off_in_elements, count) // -> sg::data_future<T>; offset AND count in ELEMENTS of T
cmd.download.data_from_buffer(typed_buf[, off, count])        // -> sg::data_future<T> — T deduced from buffer<T>; no args past the buffer = whole buffer
cmd.download.bytes_from_texture(tex, subresource={}, region={}) // -> sg::bytes_future — inline read one texture (sub)region back (needs copy_src), tightly packed; ready once the submitted list runs
cmd.ensure_layout(tex, layout, range={})                      // void — leave `tex` in `layout` when this list submits; saves the NEXT consumer a transition. no buffer overload (no layout)
cmd.prepare_for_async(tex, direction, range={})               // void — ensure_layout with the layout the BACKEND picks for ctx.upload/download/stream. sg::async_direction::{upload,download,both}
cmd.freeze(buf) / cmd.freeze(tex, layout=shader_texture)       // void — nothing writes it again; once this list submits, later lists read it UNTRACKED (no barrier, no wait). writes after assert; a BLAS without allow_update is frozen by its build
                                                              //   only needed after a list MOVED the texture: skip it then and the transfer submits a one-transition list itself and WARNS once per texture. general on all three backends today (see perf-sg-direction-specific-async-layout)
                                                              //   a FRESH texture needs nothing: its first async upload runs the one-time UNDEFINED transition on the transfer queue (vulkan), and dx12 starts in COMMON
sg::subresource_index  // { int mip_level=0; int array_layer=0; texture_aspect aspect=color }, == — addresses one subresource (point analog of subresource_range); <shaped-graphics/resource/subresource.hh>
sg::texture_region     // { tg::pos3i offset; tg::vec3i size } — a texel box. the copy APIs take cc::optional<texture_region>: none = whole subresource, empty (size<=0) = no-op, else bounds-checked. block-aligned for BC. host bytes TIGHTLY packed (row = width-in-blocks × block-bytes); <shaped-graphics/resource/texture_region.hh>
cmd.copy.buffer_bytes_region({.src, .dst, .size_in_bytes, .src_offset_in_bytes=0, .dst_offset_in_bytes=0}) // void — device→device buffer copy (src needs copy_src, dst needs copy_dst); size 0 = no-op
cmd.copy.buffer_data_region<T>({.src, .dst, .count, .src_offset=0, .dst_offset=0}) // void — typed convenience (count + offsets in elements of T; like a subspan)
cmd.copy.buffer_to_texture({.src, .dst, .src_row_pitch_in_bytes, .src_offset_in_bytes=0, .subresource={}, .region={}}) // void — buffer rows into one subresource; a BC row is a row of BLOCKS
cmd.copy.texture_to_buffer({.src, .dst, .dst_row_pitch_in_bytes, .dst_offset_in_bytes=0, .subresource={}, .region={}}) // void — buffer_to_texture's mirror: rows into the buffer, its padding left as it was
cmd.copy.texture_to_texture({.src, .dst, .src_subresource={}, .dst_subresource={}, .region={}, .dst_offset={}}) // void — a box texel for texel; ONE format both sides, no depth;
                                                   //   region is the source's (none = whole src subresource), dst_offset where it lands; one texture only between two subresources
                                                   //   pitch a multiple of sg::buffer_texture_row_pitch_alignment (256), offset of buffer_texture_offset_alignment (512)
sg::buffer_texture_row_pitch(format, width)        // isize — the smallest legal pitch for `width` texels; how a compute shader writing blocks lays out its buffer
cmd.copy.fill_buffer({.dst, .value, .offset_in_bytes=0, .size_in_bytes={}}) // void — the u32 `value` into every word; offset/size multiples of 4, none = to the end; needs copy_dst
                                                   //   native: vulkan; dx12 with readwrite_buffer; webgpu for 0; metal for four equal bytes — else uploaded (costs its size in staging)
cmd.copy.clear_texture_float({.texture, .value=tg::vec4f, .range={}})  // void — every texel of the range (none = whole texture); float/unorm/snorm format supports_typed_uav allows; needs copy_dst
cmd.copy.clear_texture_uint({.texture, .value=tg::vec<4, u32>, .range={}}) // void — the integer twin (_uint / _sint; sint takes the two's-complement bits)
                                                   //   native: vulkan; dx12 with texture_usage::image — else uploaded; no multisampled texture, no subresource an open scope draws into
auto m = cmd.debug_marker("shadows");              // sg::debug_marker_scope — a GPU marker region until `m` dies; nests; must close on the side of a rendering scope it opened on
cmd.insert_debug_marker("here")                    // void — a single named point
                                                   //   PIX events on dx12, debug-utils labels on vulkan, debug groups on webgpu/metal (none inside a rendering scope there)
// cmd.upload/download = INLINE (recorded in this list); ctx.upload/download = ASYNC (copy queue, off the
// frame path — for bulk streaming/readback). See docs/concepts/{upload,download}.async.md.
// a download's bytes land only after BOTH the submitted list runs on the GPU and the readback actor copies them.
// no advance_epoch is needed for that, and advancing does not force it either: the readback actor is what delivers.
//   co_await future.data() waits for one, co_await ctx.idle_completion() for all of them.
//   See docs/concepts/download.inline.md.
// uploading + downloading + copying the SAME buffer works in ONE list — the access tracker orders them
//   (see docs/concepts/barriers.md). Self-copy needs non-overlapping ranges.
// all three backends real.

// GPU queries (cmd.query scope). See docs/concepts/queries.md.
cmd.query.is_supported()               // bool — backend/device supports GPU timestamps? (both, where the queue family times)
cmd.query.record_gpu_timestamp()       // -> sg::gpu_timestamp — record a point-in-time GPU tick here; invalid if unsupported
// resolved + read back at submit (one batched readback per 4096-slot query heap; more records lease more heaps).

// raster rendering scope (cmd.raster scope). Bind color / depth-stencil targets + apply per-target begin-ops,
// then bind a raster_pipeline and draw. dx12, vulkan and metal all real (dx12 on WARP).
auto pass = cmd.raster.render_to({.color_targets={rtv.cleared(tg::vec4f(1,0,0,1))},       // -> sg::rendering_scope (RAII)
                                  .depth_stencil_target=dsv.cleared(1.0f)});              //   end_rendering() at scope exit
// pass.command_list() -> command_list& (for non-raster ops: .context(), .upload) | pass.render_target_size() -> tg::vec2i (targets' shared extent)
//   pass.color_formats() -> span<pixel_format const> | pass.depth_format() -> optional<pixel_format>. The raster draw calls are also on `pass`.
// view builders: view.cleared(color/depth[,stencil]) | view.preserved() | view.discarded() -> color_target / depth_stencil_target
// rendering_info { fixed_vector<color_target,max_color_targets> color_targets; optional<depth_stencil_target>; optional<viewport>; optional<tg::aabb2i> scissor; int view_count=1; string_view target_set }
//   view_count > 1: every target's view spans exactly that many array layers, and the bound pipeline's view_count matches (asserted)
//   target_set: a generated SGL target's name; bind_pipeline asserts a pipeline naming another set. Empty on either side is unchecked.
//   viewport/scissor unset => full target extent. sg::viewport { tg::pos2f offset; tg::vec2f size; float min_depth=0, max_depth=1 }
cmd.raster.manual.begin_rendering(info) / .end_rendering()   // void — same, by hand (must balance); prefer render_to

// preparing a scope — BEFORE render_to, after whatever writes what its draws read; their barriers then go out as it opens
//   vulkan (and metal, for a fragment-stage source) cannot hold a barrier inside a scope: one found at a draw splits it,
//   storing and reloading every target, and warns once ("was closed and reopened around a barrier")
cmd.raster.prepare_group(pipeline, group_index, group) / cmd.raster.prepare<G>(pipeline, group)  // what a draw of `pipeline` makes of `group`: its footprint, each texture's layout
cmd.raster.prepare_indirect_args(buffer)                // indirect records or a count | prepare_vertex_buffers({views}) | prepare_index_buffer(view)
//   inferred as the draw infers it, so it names no access; one no draw touches costs a needless barrier, one left out the split
//   cmd.raster.declare_array_*_access BEFORE the scope too: prepare_group applies it, and the scope's close ends it (not on metal yet)

// draw recording — on the `pass` scope, or equivalently cmd.raster / cmd.raster.manual (all forward to the one list); valid while a scope is open:
cmd.raster.bind_pipeline(raster_pipeline)               // void — active raster PSO + IA topology + graphics root sig
cmd.raster.bind_group(group_index, binding_group)      // void — bind at slot `group_index` (indexes the pipeline layout's groups)
cmd.raster.bind_vertex_buffers({vbuf->as_vertex_buffer<Vtx>()}, first_slot=0)  // void — also: bind_vertex_buffer(view, slot) / span overload
cmd.raster.bind_index_buffer(ibuf->as_index_buffer(sg::index_format::uint16))  // void
cmd.raster.set_viewport(vp) / .set_scissor(rect)       // void — override the scope's viewport / scissor
cmd.raster.set_viewports(span) / .set_scissors(span)   // void — viewport i for SGL's @viewport_index i, each its own
                                                       //   scissor; more than one needs feature::multi_viewport, max_viewports 16
cmd.raster.set_stencil_reference(u32) / .set_blend_constants(tg::vec4f)  // void — dynamic depth-stencil / blend state; blend constants are 0 until set, per rendering scope
cmd.raster.set_inline_constants(data|POD, offset={})   // void — root/push constants (same as cmd.compute)
cmd.raster.declare_array_buffer_access(G::arrays::member | "name", elements) / declare_array_texture_access(…)  // -> sg::array_access_declaration — as on cmd.compute, every draw while it lives; also ends with the scope
                                                         //   an element is tracked at the stages the code touches its array in (every stage of the op without a footprint)
cmd.raster.draw({.vertex_range={.offset=0,.size=3}, .instance_range={.offset=0,.size=1}})   // void — ranges are cc::offset_size {first, count}
cmd.raster.draw_indexed({.index_range={.offset=0,.size=N}, .instance_range={.offset=0,.size=1}, .vertex_offset=0})  // void
//   GOTCHA: view.offset_in_bytes + index_range.offset*index_size must be 4-byte aligned (sg::index_buffer_offset_alignment).
//   So an ODD first index into a uint16 buffer asserts — metal draws only part of the mesh, silently, and dx12/vulkan do not mind.
cmd.raster.draw_mesh_tasks(x, y = 1, z = 1)  // void — x*y*z workgroups of a mesh-shaded pipeline's task stage, or mesh stage without one;
//   only a pipeline with a mesh stage draws this way (pipeline.is_mesh_shaded()), and it asserts in draw / draw_indexed
cmd.raster.draw_mesh_tasks_indirect(args, first = 0, count = 1)  // void — `count` mesh draws, each record of buffer<sg::dispatch_args> (x, y, z) read by the GPU; a polyfilled pipeline too
cmd.raster.draw_indexed_indirect(args, first = 0, count = 1)  // void — `count` indexed draws, each record of buffer<sg::draw_indexed_args> read by the GPU
//   sg::draw_indexed_args { u32 index_count, instance_count = 1, first_index; i32 vertex_offset; u32 first_instance } — D3D12/Vk/Metal/WebGPU layout
//   args need buffer_usage::indirect_command_buffer; instance_count 0 draws nothing, and first_instance is where @instance_index starts (not 0 needs sg::feature::indirect_first_instance)
//   the count is the CPU's; one ExecuteIndirect on dx12, one call on vulkan with multiDrawIndirect, a draw per record elsewhere
cmd.raster.draw_indexed_indirect_count(args, count, max_count, first = 0, count_index = 0)  // void — the same, running min(count[count_index], max_count) records
//   the count is the GPU's (buffer<u32>, indirect_command_buffer usage): a culling pass appends what it keeps and counts it
//   needs sg::feature::indirect_draw_count — dx12 and metal always, vulkan with drawIndirectCount + multiDrawIndirect; webgpu never, and nothing emulates it
//   GOTCHA: metal has no such call and lowers it, so a max_count past 16384 costs time there, drawn or not, and a static sampler in the pipeline LAYOUT costs a draw per
//   max_count record (one in a binding group does not) — docs/concepts/indirect-draws.md
//   NO non-indexed draw_indirect, on purpose: procedural geometry draws indexed from one repeating index buffer, which shades shared vertices once
//   sg::is_aligned_index_fetch(format, view_offset, first_index) -> bool   // ask instead of asserting
```

### sg::gpu_timestamp — result of cmd.query.record_gpu_timestamp

```cpp
#include <shaped-graphics/query/gpu_timestamp.hh>
sg::gpu_timestamp t = cmd.query.record_gpu_timestamp(); // copyable value type; read AFTER submitting the list
t.is_valid()                    // bool — backed by a real query (false = default-constructed / unsupported backend)
t.is_ready()                    // bool — NON-BLOCKING poll; true once the tick landed (false before submit / forever if dropped)
t.try_get_ticks()               // -> cc::optional<cc::u64>  — raw GPU tick (polls); only DIFFERENCES are meaningful
t.try_get_seconds()             // -> cc::optional<double>   — tick * (1/frequency) (polls)
t.completion()                  // -> cc::shared_async<cc::unit const> — settles when the tick lands
co_await t.ticks()              // -> cc::u64 once it lands; fails if the readback is cancelled
// to wait for all of them: co_await ctx.idle_completion(), then t.try_get_ticks() / t.try_get_seconds()
// normal per-frame usage: poll is_ready() a frame or two later, don't block. Two timestamps around work = its GPU duration.
```

### bytes_future — download results

```cpp
#include <shaped-graphics/bytes_future.hh>
sg::bytes_future                    // returned by cmd.download.bytes_from_buffer; holds {span, pin, completion}
f.is_valid()                        // bool — backed by a real download (vs default-constructed)
f.is_ready()                        // bool — NON-BLOCKING poll; true once SETTLED, by delivery OR by cancellation
f.try_get_bytes()                   // -> cc::optional<cc::pinned_data<cc::byte const>>  (polls; nullopt unless delivered)
f.completion()                      // -> cc::shared_async<cc::unit const> — depend on it to chain WITHOUT blocking
co_await f.bytes()                  // -> the bytes once they land; the node FAILS on cancel. Await AFTER submitting the list
sg::data_future<T>                  // typed wrapper: try_get_data() -> cc::optional<cc::pinned_data<T const>>
                                    //   co_await df.data() -> cc::pinned_data<T const>; fails on a ragged byte count too
sg::make_ready_completion()         // -> cc::shared_async<cc::unit>, already settled (empty / synchronous downloads)
sg::bytes_wait_gate                 // deadlock guard: an inline readback is only waitable once its list is SUBMITTED
// to WAIT for one download, co_await f.bytes() / df.data() — not idle_completion(), which waits for everything else too
// to wait for EVERY download at once, co_await ctx.idle_completion() (see epochs), then poll the futures
// cancellation (dropped list, dropped destination) arrives as cc::async_error::make_cancelled() on completion()
// sg REQUIRES an installed ambient async scheduler (cc::install_compute_async_scheduler, or a nexus run's)
```

### render routines — reusable GPU-work units  (see docs/render-routines.md)

```cpp
#include <shaped-graphics/routine/render_routine.hh>
// A routine is a per-context singleton reached BY TYPE. Derive from the CRTP base:
class my_routine : public sg::render_routine<my_routine> { ... };
// protected virtuals (both default to a no-op) — two phases, both COROUTINES so a phase awaits instead of blocking:
cc::shared_async<cc::unit> init_once(sg::routine_init_scope)  // first init only, NEVER on reload; never cancelled
cc::shared_async<cc::unit> init(sg::routine_init_scope)       // first init + at every reload generation
//   The scope is taken BY VALUE: a coroutine's reference parameter dangles across its first suspend.
scope.context() / scope.generation() / scope.is_cancelled()
co_await scope.with_cmd([&](sg::command_list& cmd) { ... })  // record GPU init work into the TICK's shared list
//   AWAITED, not just called: a phase may resume long after its tick returned, so this parks until a window is open.
//   `f` is not a coroutine, which is what keeps a list from being held across an await.
co_await scope.yield()                     // a budget boundary inside one phase, and a cancellation check
co_await cc::async_settled(node)           // await WITHOUT short-circuiting — a bad shader is the routine's verdict
fail_init(scope)                           // void — "will not come good until a reload"; this run reports `failed`
// static entry points the CRTP adds (all reach the per-context instance by type — no handle, no registration):
my_routine::try_acquire_exclusive(cmd[, params])  // -> sg::routine_guard<my_routine>  HOLDS the routine's lock; self-> is mutable
my_routine::try_acquire(cmd[, params])           // -> sg::routine_scope<my_routine>  NO lock held; read-only
//   NEITHER INITIALIZES. Asking registers the routine; ctx.routines.tick() is what brings it up.
//   Both report three states — .is_ready() / .is_pending() / .is_failed(); no operator bool, so a site says which it means.
//   `pending` = still building. `failed` = will not come good until a reload (a shader that was never good).
my_routine::prewarm(ctx[, params])         // void — register it so the NEXT tick brings it up; it does not build anything itself
my_routine::evict(ctx[, params])           // void — drop ONE parametrization; evict_all(ctx) drops every one
// Instance memoized per thread on (context, params hash), weakly — never keeps a routine alive past evict/clear/shutdown.

// Parametrized routines: the template names the parameter's TYPE, the value is runtime.
class blit_routine : public sg::render_routine<blit_routine, sg::pixel_format> { ... params() ... };
//   one instance per distinct value; a parameter must come from a SMALL, ENUMERABLE set (documented, not enforced)

// Dependencies, declared in init and redeemed during execution:
_token = depend_on<other_routine>(ctx[, params]);   // -> sg::routine_dependency<other_routine, P>; records the edge
auto const& other = self.acquire(_token);           // CANNOT FAIL — the holder is not handed out until its subtree is ready
auto other = self.acquire_exclusive(_token);        // the same, for a dependency this routine mutates
//   ONE readiness check per entry into the routine system, not one per routine — that is what the token buys.
//   A cycle asserts where the edge is declared: it would be a deadlock, not just a hang.

// What a FALLIBLE routine's execute returns — one whose dependencies are not all static tokens:
[[nodiscard]] sg::routine_outcome   // executed | declined; a routine with only static tokens returns void instead

// Threading:
//   registry guarded (acquiring from parallel recording is fine);
//   initialization runs ONLY inside a tick, so the phases are never concurrent and a reload cannot land mid-frame;
//   _init guards the phase bookkeeping ONLY — a cc::mutex cannot be held across a co_await, so a routine's members
//     are written by init without it and the pending -> ready transition is the publication barrier;
//   the read-only scope takes no lock, so what it reaches must be immutable after init or self-guarded.
// re-init is driven by sg::reload_generation() (process-global); init_once state survives reloads,
//   and an `init` in flight when the generation moves is cancelled and restarted at the new one.

ctx.routines.tick({.budget_secs = 0.002})  // -> sg::routine_tick_result {initialized, pending, budget_exhausted, is_idle()}
                                           //    .clock_seconds swaps the clock the budget is spent against (a test advances it)
//   THE driver. A frame-boundary call: it opens and submits its own command list, so never inside one —
//   after advance_epoch, before the frame's first acquire.
//   Runs the phases on the AMBIENT async scheduler and asserts if none is installed; it participates while driving,
//   so a cc::singlethreaded_scheduler works and the phases then run inline on the ticking thread.
//   Budget is advisory PACING: it bounds how long the TICK drives, not how long an initialization takes.
co_await ctx.routines.idle_completion()    // -> the same, summed; ticks until nothing is pending, parking between ticks until a
                                           //    phase settles — never spins a never_block context. Unbounded: a test / tool /
                                           //    loading screen, never a frame path
co_await ctx.routines.progress()           // -> a running phase or work on ctx.backlog settles; ready where only a tick moves
                                           //    anything. What a frame a routine DECLINED paces on, so it neither spins nor blocks

#include <shaped-graphics/routine/routine_registry.hh>   // (via context.hh) — the ctx.routines scope; type-keyed access is private to the CRTP
ctx.routines.clear()                       // void     — waits out ctx.backlog, then drops all (VRAM pressure / context switch); runs automatically on shutdown
// Per-context: a routine's cached GPU state dies with the context that built it — never stale across contexts.

#include <shaped-graphics/routine/reload_generation.hh>
sg::reload_generation()                    // -> u64   — process-global "content-derived state invalidated" counter (read)
sg::signal_reload()                        // void     — bump it (the shader library calls this on hot reload)
```

## Resources

Buffers, textures, their views and formats, samplers, swapchains and memory.

### raw_buffer — GPU-resident, immutable shape  (abstract)

```cpp
#include <shaped-graphics/resource/raw_buffer.hh>
// abstract; a backend subclasses it. protected ctor: raw_buffer(size_in_bytes, usage)  (size 0 = empty)
b.size_in_bytes()                  // isize   (inline, cheap — no virtual call)
b.usage()                          // sg::buffer_usages
b.is_expired() / b.is_valid()      // bool    — storage reclaimed? transient auto-expires at advance_epoch
b.expire()                         // void    — free storage now (deferred); explicit early-free for persistent
b.set_debug_name("shadow atlas")   // void    — a name PIX / RenderDoc / Nsight / Xcode / a browser shows; no-op where none; buffer<T>, texture<T> and raw_texture too
// shape metadata (_size_in_bytes/_usage) is protected in the base; backend buffers inherit it
// view factories are BYTE-LEVEL only (no C++ element type); the buffer's usage must cover the access.
// For the ergonomic, element-typed views (as_readonly_buffer(), as_constants_buffer(), …) wrap in buffer<T>.
b.as_raw_readonly({.offset=,.size=})       // -> raw_buffer_view (byte-addressed SRV, shape=bytes; range in bytes; default = whole)
b.as_raw_readonly({.offset=,.size=}, stride)// -> raw_buffer_view (STRUCTURED SRV; explicit byte stride; element_count = size/stride)
b.as_raw_readwrite({.offset=,.size=})      // -> raw_buffer_view (byte-addressed UAV, shape=bytes)
b.as_raw_readwrite({.offset=,.size=}, stride)// -> raw_buffer_view (STRUCTURED UAV; explicit byte stride)
// EVERY storage view (bytes or structured) is a SUBRANGE, so: offset % 256 == 0 (WebGPU minStorageBufferOffset-
//   Alignment; some Vulkan hw) and size % 4 == 0 (WebGPU). Structured ALSO needs offset % stride == 0 and
//   size % stride == 0 (D3D12 addresses by element index: FirstElement = offset/stride).
// buffer<T> itself is exempt — it's a whole buffer recast like a span (so buffer<u16> index buffers are fine),
//   as are the draw-input views (as_vertex_buffer / as_index_buffer).
// Bypass: build the raw_buffer_view aggregate yourself. For a heterogeneous buffer: one WHOLE-buffer raw view
//   + in-shader Load<T>(byteOffset) does per-object addressing — see docs/concepts/views.md.
// try_ TWINS: every storage/constants factory above has one (try_as_raw_readonly/readwrite -> both overloads + whole-buffer;
//   try_as_raw_constants_buffer -> its one byte-range overload) -> cc::optional, nullopt when the RANGE is bad (bounds / 256 / %4 / stride).
//   A missing buffer_usage flag still ASSERTS (you chose usage at creation). Draw-input views have no twin.
b.as_raw_constants_buffer({.offset=,.size=}) // -> sg::raw_buffer_view (constants_block; offset 256-aligned; size <= 64 KiB)
b.as_raw_vertex_buffer({.offset=,.size=}, stride_in_bytes)  // -> vertex_buffer_view (explicit stride)
b.as_index_buffer(format=uint16)           // -> index_buffer_view (whole buffer)
b.as_raw_index_buffer(format, {.offset=,.size=})            // -> index_buffer_view (byte range; width from format)
// re-type up to the typed wrapper (inverse of buffer<T>::raw()); same shape check as buffer<T>::from_raw:
b.as_buffer<T>()                           // -> buffer<T>              (asserts byte size is a whole number of T)
b.try_as_buffer<T>()                       // -> cc::optional<buffer<T>> (nullopt on a trailing partial element)
```

### buffer<T> — typed buffer wrapper  (element type fixed at compile time)

```cpp
#include <shaped-graphics/resource/buffer.hh>       // the typed buffer<T> wrapper
sg::buffer<T>                              // GPU-side span<T>: wraps a raw_buffer_handle, T fixed at compile time
// create typed (preferred): element_count -> byte size = count * sizeof(T); returns the wrapped buffer<T>:
ctx.persistent.create_buffer<Particle>(1000, usage, alloc={})  // -> sg::buffer<Particle>  (+ try_ twin)
ctx.transient.create_buffer<Particle>(64, usage)               // -> sg::buffer<Particle>  (transient; no allocation_info)
// create FILLED (preferred for a buffer with contents): sized to the data, filled via ctx.upload — no command list; usage gains copy_dst:
ctx.persistent.create_buffer_from_data(particles, usage, alloc={})  // -> sg::buffer<T>, T = the range's element (vector, span, pinned_data, C array)
ctx.persistent.create_buffer_from_pod(params, usage, alloc={})      // -> sg::buffer<T> holding one element
ctx.persistent.create_buffer_from_bytes(bytes, usage, alloc={})     // -> raw_buffer_handle (a byte range)
ctx.transient.create_buffer_from_data / _from_pod / _from_bytes(cmd, …, usage)  // transient: uploaded INLINE into cmd, visible to its later commands
//   a transient resource can never be the target of ctx.upload / ctx.download / ctx.stream — those assert (raw_buffer::scope())
//   an rvalue owner or a pinned_data is uploaded in place; an lvalue / span / C array is copied once. a later list reading it auto-waits
sg::buffer<T>::from_raw(raw_handle)         // wrap a raw handle: byte size must be a whole number of T (asserts); try_from_raw -> cc::optional
sg::buffer<T>::from_raw_clamped(raw_handle) // wrap, flooring to whole elements (a trailing partial element is ignored)
buf.reinterpret_as<U>()                     // -> buffer<U>; static_assert sizeof(T)%sizeof(U)==0 (U tiles T, e.g. buffer<vec3f>->buffer<float>)
buf.try_reinterpret_as<U>()                 // -> cc::optional<buffer<U>>; general case (any U); nullopt when size % sizeof(U) != 0
buf.element_count()                        // isize — size_in_bytes / sizeof(T) (truncates)
buf.size_in_bytes() / buf.usage()          // isize / sg::buffer_usages
// view factories infer the element type from T (no <T> spelled), else identical to raw_buffer's:
buf.as_constants_buffer(element_index=0)     // -> constants_buffer_view<T>    (binds ONE element as a cbuffer; byte offset element_index*sizeof(T) must be 256-aligned; only where T is a constants_element)
                                           //   a buffer of constants_buffer usage spans whole 256-byte units on dx12, so a view of a 32-byte T at its end is a legal CBV
buf.as_readonly_buffer({.offset=,.size=})  // -> readonly_buffer_view<T>   (only where T is a view_element; range in elements of T)
buf.as_readwrite_buffer({.offset=,.size=}) // -> readwrite_buffer_view<T>  (only where T is a view_element)
//   these are SUBRANGES: byte offset (= range.offset * sizeof(T)) must be 256-aligned, byte size a multiple of 4
buf.try_as_readonly_buffer(...) / try_as_readwrite_buffer(...) / try_as_constants_buffer(idx)  // -> cc::optional<view>
//   nullopt on a bad range (bounds / 256 / %4); missing usage still asserts. Whole-buffer overloads have twins too.
buf.as_vertex_buffer() / (range)           // -> vertex_buffer_view (stride = sizeof(T); range in vertices of T)
                                           //   stride only for now — not yet tied to the pipeline's vertex_input_layout
buf.as_index_buffer() / (range)            // -> index_buffer_view  (only buffer<u16>/buffer<u32>; width follows T; range in indices)
```

### rebar_buffer<T> — device memory the CPU writes in place  (needs sg::feature::rebar)

```cpp
#include <shaped-graphics/resource/rebar_buffer.hh>
ctx.supports(sg::feature::rebar)                         // Resizable BAR, a D3D12 GPU upload heap, or unified memory; never the 256 MiB window
ctx.persistent.create_rebar_buffer<T>(count, usage)      // -> sg::rebar_buffer<T>, dedicated, mapped for its life; contents start undefined
rb.write(element_offset, span)                           // ONE memcpy into the mapping — the whole CPU surface: no read, no pointer
//   NO SYNC: write before the submit of a list that reads the range; never over a range an in-flight epoch reads (slice per epoch)
//   write-combined: assemble in CPU memory, then large sequential writes; a CPU read is many times slower than a write
rb.as_buffer()                                           // -> sg::buffer<T> const& — every view factory: as_readonly_buffer, as_vertex_buffer, …
rb.raw() / rb.element_count() / rb.size_in_bytes()
```

### pixel_format — texel formats  (restrictive; all backends have an equivalent)

```cpp
#include <shaped-graphics/resource/pixel_format.hh>
sg::pixel_format             // enum: undefined, r8/rg8/rgba8 (unorm/snorm/uint/sint) + rgba8/bgra8 _unorm & _unorm_srgb,
                             //   r/rg/rgba 16f & 32f & int, rgb10a2_unorm, rg11b10_float,
                             //   depth16_unorm/depth32_float/depth32_float_stencil8, bc1..bc7 (feature-gated),
                             //   r/rg/rgba 16 _unorm & _snorm (feature-gated: extended_image_formats, any usage)
sg::is_depth_format(f)          // bool  — depth or depth-stencil
sg::is_depth_stencil_format(f)  // bool  — depth AND stencil planes
sg::has_stencil(f)              // bool  — carries a stencil plane
sg::is_srgb_format(f)           // bool  — hardware applies the sRGB transfer function on read/write
sg::is_integer_format(f)        // bool  — _uint / _sint: loaded as integers, never filtered, never block-compressed
sg::is_compressed_format(f)     // bool  — BC block-compressed (4x4 blocks)
sg::supports_typed_uav(f)       // bool  — can carry a typed UAV, i.e. texture_usage::image; false for sRGB, BC and depth
                                //         an sRGB format is still RENDERABLE, so a raster pass is how you write one (sr::raster_box_filter_mipmap_routine)
sg::is_portable_image_format(f) // bool — storage every device takes (core WebGPU's set); any other typed-UAV format needs
                                  //         feature::extended_image_formats, so gate compute writes on both
sg::is_float32_format(f)        // bool  — r32/rg32/rgba32_float: filtering one needs feature::float32_filtering
sg::is_norm16_format(f)         // bool  — r16..rgba16 _unorm/_snorm: a texture of one, of ANY usage, needs feature::extended_image_formats;
                                //         read_write needs feature::readwrite_norm16_image_formats (never webgpu/metal), filtering
                                //         feature::norm16_filtering (never webgpu); both refused on every backend without it
sg::format_block_size(f)        // int   — bytes per texel, or per 4x4 block for BC (0 for undefined)
sg::format_block_extent(f)      // int   — 1 (uncompressed) or 4 (BC)
sg::format_aspect_count(f)      // int   — subresource planes (1, or 2 for depth+stencil)
sg::format_aspect_at(f, i)      // texture_aspect — the plane at POSITIONAL index i: 0 is color on a color format,
                                //   depth on a depth one. Never cast an aspect index to texture_aspect directly.
```

### texture — GPU-resident texture  (raw resource + typed wrapper)

```cpp
#include <shaped-graphics/resource/raw_texture.hh>   // the raw resource + its description
#include <shaped-graphics/resource/texture.hh>       // the typed texture<Traits> wrapper + shape typedefs
sg::texture_description      // { format, dimension(d1/d2/d3), width/height/depth, mip_levels,
                             //   array_layers (cc::optional<int>; nullopt = not an array),
                             //   sample_count (>1 = MSAA), is_cube, usage, initial_layout }
  .initial_layout            // cc::optional<texture_layout>; the layout it RESTS in before first use.
                             //   nullopt derives from usage; `undefined` / `present` are rejected. dx12 ignores it.
  .resolved_initial_layout() // -> texture_layout; the field, or the derivation. Never undefined/present.
sg::raw_texture_handle       // std::shared_ptr<sg::raw_texture const> — the general/raw resource
t->width()/height()/depth()  // int — extents (height/depth per dimension)
t->mip_levels()/sample_count()/array_layers()  // int
t->format()                  // sg::pixel_format
t->is_array()/is_cube()/is_multisampled()      // bool  — derived shape queries
sg::texture_usage            // ONE usage: copy_src/copy_dst, texture, image, render_target, depth_stencil
sg::texture_usages           // cc::flags<texture_usage> — the SET a description carries and a texture reports
// create the raw resource (full desc; untyped handle):
ctx.persistent.create_raw_texture(desc)        // -> raw_texture_handle  (dedicated; throws sg::allocation_exception; + try_ twin)
ctx.transient.create_raw_texture(desc)         // -> raw_texture_handle  (dedicated for now; auto-expires; + try_ twin)
// typed factories (preferred): shape-specific description (only the free params) -> the wrapped texture<Traits>:
#include <shaped-graphics/resource/texture_descriptions.hh>
ctx.persistent.create_texture_2d({.format=..., .width=256, .height=128, .usage=...})  // -> sg::texture_2d  (+ try_ twin)
ctx.transient.create_texture_2d({...})         // -> sg::texture_2d  (transient; no allocation_info param)
//   one per typedef: create_texture_1d/2d/3d/cube/1d_array/2d_array/cube_array/2d_ms/2d_array_ms/cube_ms/cube_array_ms
//   cubes take .size (edge length; width==height); cube arrays take .cube_count; MS take .sample_count (no .mip_levels)
//   generic core: create_texture(desc) / try_create_texture(desc) deduce the shape from the description type
// typed wrapper: shape fixed at compile time; getters gated by concepts (depth() only on 3D, etc.)
sg::texture_2d::from_raw(raw_handle)           // wrap a raw handle; asserts the raw shape matches (try_from_raw -> optional); .raw() -> raw_texture_handle
raw->as_texture_2d() / raw->try_as_texture_2d()// same, straight off the handle (one accessor per typedef: as_texture_1d/2d/3d/cube/…/cube_array_ms; try_ -> optional)
// Each factory takes a shape-specific param bag (Traits::*_params); ranges are view_range{start,count} where count<0 = to the end of the axis.
// texture (sampled, SRV) — needs texture usage. Natural dimension:
tex.as_texture_view({.mips={.start=1}})       // -> texture_view<VT>  (VT deduced; whole; params name only this shape's axes)
//   texture_params fields: .mips always; .slices (arrays); .cubes (cube arrays)
tex.as_texture_2d_view({.slice=3})            // array/cube -> Texture2D: one slice/.face/{.cube,.face}
tex.as_texture_1d_view({.slice=3})            // 1D array -> Texture1D
tex.as_texture_cube_view({.cube=2})           // cube array -> one TextureCube
tex.as_texture_2d_array_view({.slices={...}}) // cube / cube array -> Texture2DArray (faces as a flat 2D array)
// image (storage, UAV) — needs image usage; single mip; not on MS (a cube binds as a 2D-array image):
tex.as_image_view<F>({.mip=1})                // -> image_view<VT, F>  (VT deduced; asserts the texture's format is F)
tex.as_any_image_view({.mip=1})               // -> any_texture_view<VT> of kind image — the twin for a runtime format
//   image_params fields: .mip always; .slices (arrays/cubes); .depth_slices (3D, the W/Z axis)
tex.as_image_2d_view<F>({.slice=3,.mip=0})    // array/cube -> Texture2D    tex.as_image_1d_view<F>({.slice=3})  (+ as_any_ twins)
// render-target / depth-stencil views (2D-shaped only; single mip; MSAA allowed; NOT shader-facing — no raw_view):
tex.as_render_target_view({.mip=1})            // -> render_target_view  (needs render_target usage + color format)
tex.as_depth_stencil_view()                    // -> depth_stencil_view  (needs depth_stencil usage + depth format)
tex.as_render_target_2d_view({.slice=2})       // array/cube -> one layer/face as a 2D target (also _depth_stencil_)
// typedefs: texture_1d/2d/3d, texture_cube, texture_1d_array/2d_array/cube_array,
//           texture_2d_ms/2d_array_ms/cube_ms/cube_array_ms
// bind a texture view in a compute dispatch → it auto-transitions via shader_layout_of:
// texture → texture_layout::shader_texture (SRV), image → shader_image (UAV).
```

### views — strongly-typed resource views  (see docs/concepts/views.md)

```cpp
#include <shaped-graphics/resource/views.hh>
sg::view_element<T>          // concept: T is `byte`, or sizeof(T) % 4 == 0 (GPUs load DWORD-aligned)
sg::constants_element<T>       // concept: view_element + size multiple of 16 and <= 64 KiB (excludes byte)
sg::constants_buffer_view<T>          // constants block of T   (cbuffer/UBO)          — view_class::constants
sg::readonly_buffer_view<T>         // read array of T      (SRV / read SSBO)      — view_class::readonly  (T=byte → bytes)
sg::readwrite_buffer_view<T>        // rw array of T        (UAV / rw SSBO)        — view_class::readwrite (T=byte → bytes)
// each holds a raw_buffer_handle + range; pure value (no GPU alloc). Made via buffer.as_*() above.
sg::texture_view<VT>         // sampled texture (SRV); VT = texture_view_traits<Dim>  — view_class::texture
sg::image_view<VT, F>        // storage image (UAV) of texel format F (the binding contract); VT: no cube/MS — view_class::image
// each holds { raw_texture_handle, subresource_range }; a texture view adds a runtime pixel_format, an image view depth_slice_range (3D).
// sg::accepts checks a bound image's format against a binding that declares its image_format.
// an image's read / write / read_write is the BINDING's access, never the view's.
//   Made via texture<Traits>.as_*_view() (returns the precise VT).
// view traits: tv_1d / tv_1d_array / tv_2d / tv_2d_array / tv_2d_ms / tv_2d_ms_array / tv_3d / tv_cube / tv_cube_array
sg::texture_view_2d  sg::image_view_2d<F>   // shape typedefs, one per view traits: texture_view_<shape> for all nine, image_view_<shape><F> for 1d / 1d_array / 2d / 2d_array / 3d
sg::buffer_view<T>           // class-erased middle: any view class of a buffer of T (bound_as is a runtime field); leaves convert implicitly
sg::any_texture_view<VT>     // kind-erased middle: a texture or an image of dimension VT::dimension (bound_as is a runtime field)
sg::tlas_view                // ray-tracing TLAS (SRV, VA-addressed) — view_class::acceleration_structure. Via tlas.as_view()
sg::view_class               // constants | readonly | readwrite (buffers) | texture | image | acceleration_structure
sg::view_shape               // constants_block | structured | bytes | texture | acceleration_structure   (layout)
sg::raw_view                 // = cc::variant<raw_buffer_view, raw_texture_view, raw_tlas_view, vacant_view> — erased sum every typed view converts into
sg::vacant_view              // {} — a vacant ARRAY element (no view); the backend synthesizes its null descriptor from the binding; a WRITE through one is UB
sg::is_vacant(rv)            // bool — gate on it before view_class_of / shape_of (a vacancy has neither)
v.to_raw()  /  (implicit)    // -> raw_view; sg::view_class_of(rv) / sg::shape_of(rv) read the active arm's class/shape
sg::try_as_buffer_view(rv)   // -> raw_buffer_view const*, null on a different arm (+ _texture_ / _tlas_; as_*_view asserts instead)
// backends visit the arm (raw_buffer_view | raw_texture_view | raw_tlas_view | vacant_view) to build the native descriptor
// raw arms are also the directly-usable "raw" binding vocabulary for tooling
// INVERSE (erased -> typed leaf): as_* asserts (view class, +dimension for textures); try_as_* -> cc::optional (nullopt on mismatch / wrong arm)
mid.as_readonly() / as_readwrite() / as_constants()   // buffer_view<T> middle -> the leaf (only the runtime view class is pinned)
mid.as_texture() / as_image<F>()                    // any_texture_view<VT> middle -> the leaf (as_image: image VT only; checks F)
arm.as_readonly<T>() / as_readwrite<T>() / as_constants<T>()   // raw_buffer_view arm -> leaf (you supply T)
arm.as_texture<VT>() / as_image<VT, F>()                     // raw_texture_view arm -> leaf (you supply VT; checks view dimension)
sg::as_readonly_buffer<T>(rv) / as_readwrite_buffer<T> / as_constants_buffer<T>    // raw_view -> buffer leaf in one call (+ try_ twins)
sg::as_texture<VT>(rv) / as_image<VT, F>                                         // raw_view -> texture / image leaf in one call (+ try_ twins)
// deferred: texel buffers (typed linear buffers). samplers: see sampler.hh
```

```cpp
// also in views.hh: render-target / depth-stencil target views — NOT shader-facing (do not erase to raw_view)
sg::render_target_view       // color render target (RTV) — made via texture<Traits>.as_render_target_view()
sg::depth_stencil_view       // depth-stencil target (DSV) — via .as_depth_stencil_view()
// each holds { raw_texture_handle, texture_view_dimension, pixel_format, subresource_range } (single mip).
v.texture() v.dimension() v.format() v.range()   // getters
v.width() v.height()         // int — the viewed mip's pixel size (mip-adjusted, >= 1)
v.size()                     // -> tg::vec2i (width, height) — drive a dispatch / transient texture with this
v.aspect_ratio()             // -> float  width/height; both clamped >= 1, so never divides by zero
// Do NOT erase to raw_view (never shader-visible / in a binding group); a backend consumes them directly.
sg::is_render_target_format(f) // bool — a renderable color format (not depth, not compressed, not undefined)
```

### samplers — how a shader reads a texture  (see docs/concepts/bindings.md)

```cpp
#include <shaped-graphics/binding/sampler.hh>
sg::sampler                 // { min/mag/mip_filter; address_u/v/w; mip_lod_bias; max_anisotropy;
                            //   min/max_lod; cc::optional<compare_op> compare }  — value type, ==
                            //   defaults = trilinear, repeat, no anisotropy, no comparison (max_lod = sampler::lod_max)
sg::sampler_filter          // nearest | linear
sg::sampler_address_mode    // repeat | mirror_repeat | clamp_edge   — no border / mirror-once: WebGPU has neither
sg::compare_op              // never|less|equal|less_equal|greater|not_equal|greater_equal|always (comparison/shadow sampler)
// mip_lod_bias and max_anisotropy pick dx12's level on every backend: NVIDIA's vulkan driver blends anisotropic mips up
//   to 1/4 level later, and sg's vulkan backend biases that away (docs/concepts/anisotropic-lod.md)
// two ways in (see the bind path): STATIC = named_sampler on create_binding_group_layout (baked into the pipeline layout's root sig);
//                                  DYNAMIC = named_sampler on create_binding_group (written to a sampler heap).
// per backend: dx12 puts them in their own descriptor heap + root table, vulkan makes a group's statics the set
//   layout's immutable samplers, metal writes them into the group's argument buffer at their binding index.
//   A pipeline-level static sampler (a bound_sampler, on no group) at register n: dx12 s<n> in its space, vulkan and webgpu
//   group 3 binding n + 1, metal [[sampler(n)]]. n < sg::max_bound_samplers (16), unique whatever the space, on every backend.
```

### swapchain — window presentation  (see docs/concepts/presentation.md; dx12 + vulkan, via ctx.create_swapchain)

```cpp
#include <shaped-graphics/present/swapchain.hh>
sg::swapchain_description       // { native_window window; int buffer_count=2 (>=2); pixel_format format=bgra8_unorm;
                                //   present_mode present_mode=vsync; bool enable_hdr=false;
                                //   cc::optional<tg::vec2i> headless_extent (set => no window, fixed size) }
sg::native_window               // { window_platform platform; void* display; void* handle; u64 window_id; tg::vec2i client_size }
                                //   win32: handle=HWND | xlib/xcb: display + window_id | wayland: display + handle
                                //   .is_valid() states which slots that platform needs; ::from_win32(hwnd) is the shorthand
                                //   client_size is REQUIRED on wayland and web_canvas (no size of their own), ignored elsewhere
                                //   web_canvas: handle is a CSS selector string ("#canvas"); wasm only
sg::present_mode                // vsync (wait for vblank) | immediate (uncapped, may tear)
ctx.supports_headless_present()   // bool — may a swapchain_description carry a headless_extent here?
                                  //   vulkan: VK_EXT_headless_surface + VK_KHR_swapchain. dx12: always (it emulates)
auto sc = ctx.create_swapchain({.window = win->native_window()});  // -> swapchain_handle (fallible twin: ctx.try_create_swapchain)
// per frame:
sc->set_window_size({w, h});          // wayland only reads it (no size on the surface); harmless elsewhere — call it unconditionally
auto rt = sc->acquire_backbuffer();   // -> render_target_view for the current back buffer (auto-resizes to the window, once/epoch)
auto size = rt.size();                   // -> tg::vec2i, THIS frame's size — the swapchain has no size getter (a later acquire may resize)
float aspect = rt.aspect_ratio();        // -> float, for the projection; rt.width() / rt.height() are still there as ints
//   ... render into rt this frame (rt.cleared(color) / cmd.raster.render_to({.color_targets = {...}})) ...
ctx.submit_command_list_and_present(*sc, std::move(cmd));  // the present path: folds the present-layout transition into cmd,
                                                           //   submits, then presents — exactly one per successful acquire
auto st = sc->try_present_statistics();  // -> optional<present_statistics>, once a frame after the present: dx12 windowed only
//   .queued_present, .shown_present, .shown_blank, .refresh_period_secs — two shown presents more than one blank apart missed a vblank
//   .shown_secs: when shown_present reached the display, on cc::current_time_steady_secs, so it lines up with the caller's own readings
sc->format() sc->buffer_count() sc->present_mode() sc->is_hdr_enabled() sc->window() sc->description()
// acquire / submit_command_list_and_present throw sg::device_lost_exception on device loss. Bad handle / count / format asserts.
```

### memory placement — heaps & alloc-info

```cpp
#include <shaped-graphics/fwd.hh>
sg::lifetime_scope                      // persistent | transient  (hard lifetime contract; transient expires at epoch retire)
#include <shaped-graphics/memory/allocation_info.hh>
sg::allocation_info                     // value type: where a resource's memory lives (cheap to copy)
ai.heap                                 // memory_heap_handle — null = dedicated / self-allocating
ai.offset / ai.size_in_bytes            // isize — placement within `heap` (ignored when dedicated)
ai.scope                                // sg::lifetime_scope
ai.is_dedicated()                       // bool — heap == nullptr (owns its allocation; "committed" in dx12)
ai.is_placed()                          // bool — heap != nullptr (sub-allocated into a shared heap)

#include <shaped-graphics/memory/memory_heap.hh>
sg::memory_requirements                 // { isize alignment_in_bytes; isize size_in_bytes; }  (backend-reported)
// abstract, immutable; a backend subclasses it. shared via memory_heap_handle = shared_ptr<memory_heap const>
h.size_in_bytes()                       // isize — total underlying allocation
h.memory_requirements_for_buffer(size, usage)         // -> memory_requirements (alignment + actual occupied size)
h.acquire_allocation_for_buffer(size, usage, offset)  // -> allocation_info, const (validates offset alignment/bounds, mints handle back to h; no tracking)
// protected pure-virtual query_buffer_requirements(size, usage) is the backend hook both public methods build on
// flow: query reqs -> your allocator picks offset -> h.acquire_allocation_for_*(...) -> pass allocation_info to create_*
// create_raw_buffer takes the allocation_info; dedicated and placed both work on dx12 (CreatePlacedResource).
// Textures are not placeable — memory_heap only sizes buffers.
```

## Pipelines & Bindings

What a shader binds, and the pipelines that run it.

### bindings & compiled shaders — reflection data model  (see docs/concepts/bindings.md)

```cpp
#include <shaped-graphics/binding/binding.hh>
sg::binding_type            // constants_buffer | buffer | bytes | texture | image | sampler | acceleration_structure
                            //   the resource kind, as SGL names it   (replaces D3D_SHADER_INPUT_TYPE)
sg::access_mode             // read | write | read_write — SGL's unmarked / out / mut; write only on an image
sg::is_valid_access(type, access) // bool — image: all three; buffer/bytes: read|read_write; everything else: read
sg::binding                 // { cc::string name, reflected_name (diagnostics only; set where a compiler edge renamed it); cc::optional<u32> group_index, space; u32 index, count; binding_type type; access_mode access = read; cc::optional<isize> block_size;
                            //   cc::optional<texture_view_dimension> texture_dimension }  — reflected for texture kinds; hand-written array bindings must set it
                            //   + what a WebGPU bind group layout needs and dx12/vulkan ignore:
                            //   shader_stages visibility        — EMPTY = not known (treated as every stage), never "no stage"
                            //   cc::optional<pixel_format> image_format   — image only; WGSL and SGL declare it, HLSL via #pragma sc format
                            //   cc::optional<texture_sample_type> sample_type  — texture: filterable_float|unfilterable_float|depth|sint|uint
                            //   cc::optional<sampler_binding_type> sampler_type // sampler: filtering|non_filtering|comparison
                            //   index = SPIR-V/WGSL @binding, HLSL register; count > 1 = bounded array (.is_array()); count 0 = unbounded -> layout creation ERRORS (no WebGPU equivalent)
                            //   group_index = descriptor set / @group (SPIR-V) — PINS the bind slot: every bind_group asserts it matches
                            //   space = HLSL register space (DXC reflection only) — a register-numbering namespace, never a bind slot
                            //     absent = "no register spaces in this language", NOT space 0 (distinct layout hashes); dx12 REQUIRES one -> hand-written bindings say .space = 0
sg::group_index_of(bindings) // -> cc::optional<u32>  the one group index they agree on (they must); what a group layout inherits
sg::view_class_of(binding)  // view_class it expects (a buffer's access picks readonly|readwrite)  |  sg::shape_of(type) // view_shape
sg::accepts(binding, raw_view) // bool — a bound view satisfies the binding (view class & shape match)
sg::is_same_kind(a, b)      // bool — same kind, and same access unless an image (one UAV serves an image's three)
b.is_writable()             // bool — access != read; WebGPU forbids it in the vertex stage
sg::is_sampler(type)        // bool — a sampler binding (bound as a sampler, not a view)
sg::apply_stage_visibility(bindings, stage)  // void — stamp one stage into every binding's visibility; a compiler calls it once, reflection never knows the stage
sg::merge_bindings({s0.bindings, s1.bindings, ...})  // -> cc::vector<binding>  union by name, first-seen order — one root sig must cover every stage
sg::merge_bindings(into, from)          // void — same merge, accumulating into a cc::vector<binding> stage by stage
                            //   first-seen wins on every field EXCEPT visibility, which is UNIONED — accumulating the declaring stages is the point
sg::split_off_sampler_bindings(v)       // -> cc::vector<binding>  REMOVES the sampler bindings from v and returns them (both keep order)
                            //   split off the samplers you bind register-wise (pipeline_layout static_samplers); leaving one in the group claims its register twice

#include <shaped-graphics/binding/compiled_shader.hh>
sg::shader_stage            // vertex | tessellation_control(hull) | tessellation_evaluation(domain) | geometry | fragment | compute | raygen | closest_hit | any_hit | miss | intersection | callable
sg::is_raytracing_stage(s)  // bool — one of the six RT stages;  sg::is_compute_stage(s) — the compute stage
sg::shader_format           // dxil | spirv | metal_lib | wgsl — which backend consumes the blob (ctx.accepts_shader_format(f)); wgsl is SOURCE text, not bytecode
// sg only CONSUMES compiled shaders. Producing one — packages, compilation, hot reload — is
// shaped-shader-library's job; docs/shaders.md is the front door for the whole shader system.
sg::compiled_shader         // { stage; format; entry_point; cc::vector<byte> bytecode; cc::vector<binding> bindings;
                            //   cc::optional<compute_dimensions> workgroup_size; compiler_info compiler; ...;
                            //   cc::optional<feature_set> required_features }  — value type
                            //   required_features: EMPTY = portable baseline, NULLOPT = unknown (HLSL / raw WGSL cannot say);
                            //   slib fills it for an SGL shader from its `require`s; never cached, like target_set
sg::compiled_shader_handle  // std::shared_ptr<compiled_shader const>
// data model only: no compiler yet (construct by hand / future loader)
```

### bind path — group layout / pipeline layout / pipeline / group + compute dispatch  (all three backends real)

```cpp
#include <shaped-graphics/binding/binding_group_layout.hh>   // + pipeline_layout.hh / compute_pipeline.hh / binding_group.hh
sg::binding_group_layout / sg::pipeline_layout / sg::compute_pipeline / sg::binding_group  // abstract; backend subclasses; *_handle = shared_ptr<T const>
layout->group_index()       // -> cc::optional<u32> — inherited from the bindings; set = bindable at that ONE slot (every backend's bind_group asserts it)
sg::named_view              // { cc::string name; bound_view view }  — input to create_binding_group (a typed view converts)
sg::bound_view             // one raw_view (stored inline, `.view = tex.as_texture_view()`) or a cc::vector<raw_view> for an array binding
                            //   scalar binding: exactly 1 view; array binding (count > 1): exactly `count`, one per element (`.view = cc::move(vec)`)
                            //   vacant array element = sg::vacant_view{} -> null descriptor synthesized from the BINDING (type + texture_dimension)
                            //   a WRITABLE binding that is no array (b.is_writable(), count 1) always holds memory: a 0-byte buffer view there is an error naming it
                            //   an array element may be null (vacant or 0 bytes) even in a writable array: a write through it is UB, the app's to avoid
                            //   consumers read both arms via .span() / .size()
sg::slotted_view            // { binding_slot slot; bound_view view }  — the same input keyed by SLOT (a position in layout->bindings()), for generated code that already knows it
                            //   `{}` is ambiguous under the two overloads: pass `cc::span<sg::named_view const>()` to mean "no views"
sg::named_sampler           // { cc::string name; sampler sampler; int element = 0 }  — name-matched: static (on group layout) or dynamic (on group)
                            //   a sampler ARRAY (count > 1, binding_arrays) is dynamic only: a group supplies one per element, each naming its element
sg::bound_sampler           // { binding binding; sampler sampler }  — register-bound static sampler, attached to a pipeline_layout
sg::max_binding_groups      // int (3) — group slots a CALLER gets (== cmd.compute.bind_group's `group_index`); same on every backend
sg::reserved_binding_group  // int (3) — the slot above them, sg's own: inline-constant emulation where a backend has no
                            //   push constants, later RT emulation and shader-side diagnostics. WebGPU guarantees 4, so 3 + 1 fits everywhere
sg::pipeline_layout_description   // { small_vector<binding_group_layout_handle, max_binding_groups> groups; cc::vector<bound_sampler> static_samplers }  — groups ordered; index = bind slot
sg::compute_pipeline_description  // { compiled_shader const& shader; pipeline_layout_handle layout; pinned_data<byte const> cached_pipeline={} }
compute_pipeline.cached_pipeline_data()  // -> pinned_data<byte const> — backend's serialized PSO blob; persist + feed back via desc.cached_pipeline (empty if unsupported / accelerator only, NOT in the cache key)
pipeline.used_cached_pipeline()          // -> bool — did creation actually CONSUME desc.cached_pipeline? false = none given, or the backend rejected it
pipeline.driver_statistics()             // -> vector<driver_statistic {executable, name, description, value}> — the driver's own figures (AMD: VGPRs, SGPRs; Intel: instructions, blocks); empty unless vulkan_config::capture_driver_statistics
pipeline.driver_representations()        // -> vector<driver_representation {executable, name, description, text}> — AMD's ISA as text, Intel's none; empty unless vulkan_config::capture_driver_representations
                                         // A rejection is the exact "this persisted blob is stale" signal (driver update, other adapter) — refresh the entry on it, never on a byte compare
layout->structural_hash()                // -> cc::hash128 on binding_group_layout / pipeline_layout — content identity, NOT the handle address; stable across processes, so it can key a persistent cache
// layouts + pipelines are schemas/PSOs (not lifetime-scoped) -> the RAW ctx.uncached scope. Prefer ctx.cached (below).
ctx.uncached.create_binding_group_layout(span<binding const>, span<named_sampler const> statics={})  // -> binding_group_layout_handle (name-matched statics baked into the root sig by the pipeline layout; + try_ twin)
ctx.uncached.create_pipeline_layout({.groups={gl0, gl1, ...}, .static_samplers={...}})  // -> pipeline_layout_handle (ordered group layouts + extra register-bound static samplers -> one root signature; + try_ twin)
                            //   non-empty .static_samplers on vulkan / metal: try_ returns an error, this throws sg::pipeline_creation_exception
ctx.uncached.create_compute_pipeline({.shader=, .layout=})               // -> compute_pipeline_handle (.layout is a pipeline_layout; blocking build; throws sg::pipeline_creation_exception; + try_ twin)
ctx.uncached.create_raster_pipeline({.layout=, .vertex_shader=, .fragment_shader=, .vertex_input=, .color_targets={{...}}, ...})  // -> raster_pipeline_handle (blocking build; throws; + try_ twin)
ctx.uncached.create_compute_pipeline_async(desc)  // -> shared_async<compute_pipeline_handle>; free-threaded; the desc's shader must outlive it (+ _raster_ twin)
// binding_group IS a per-scope descriptor allocation -> ctx.persistent / ctx.transient (instantiates a group layout):
ctx.persistent.create_binding_group(group_layout, span<named_view const>, span<named_sampler const> dyn={})  // -> binding_group_handle (validated vs group layout; + try_ twin)
ctx.transient.create_binding_group(group_layout, span<named_view const>, span<named_sampler const> dyn={})   // -> binding_group_handle per-epoch (ring-allocated); layouts/pipeline come from ctx.uncached (+ try_ twin)
// both scopes take span<slotted_view const> as well — same validation, no name lookup; a slot naming a sampler or past the end is an error, never a wrong bind
// a GENERATED group struct (slib's binding pass) is taken directly, against a layout acquired from its declarations:
sg::declared_binding_set     // concept in binding/binding_group.hh — { declared_bindings(); declared_samplers(); gather() }
sg::declared_binding_group   // ... and `group_index`, which only `scope.bind<G>(group)` needs; an SGL group has none
sg::declared_inline_constants  // { static binding inline_binding(); } — a generated @inline block
ctx.cached.acquire_pipeline_layout<frame, work, constants>(static_samplers = {})
                             // -> pipeline_layout_handle from generated types alone: each binding set is the group at its
                             //    position among the sets, and one inline-constants type is the inline block
                             //    non-empty static_samplers THROW sg::pipeline_creation_exception on vulkan / metal (no try_ twin)
ctx.cached.acquire_binding_group_layout<G>()                    // -> binding_group_layout_handle from G's declarations alone
ctx.cached.acquire_binding_group_layout<G>(span<named_sampler const>)  // + static samplers G left undeclared; one it DID declare asserts
ctx.transient.create_binding_group(cmd, layout, G{...})         // -> binding_group_handle; the layout is PASSED IN, not re-acquired per call
                                                                //   cmd: the list it is used in; a G with plain members uploads its constants inline there
ctx.persistent.create_binding_group(layout, G{...})             // which scope you call IS the lifetime
                                    // a sampler G gathers that `layout` declares static is dropped, so the
                                    // samplers overload above pairs with this
scope.bind<G>(group)                                            // binds at G::group_index; on raster / compute / raytracing scopes
layout->bindings()          // -> span<binding const> — the reflected bindings the schema was built from, in declaration order; a binding's position IS its binding_slot
layout->static_samplers()   // -> span<named_sampler const> — the ones baked in at creation; part of the structural identity, and what create_binding_group(layout, G{...}) drops from what G gathered

// staging_binding_group — MUTABLE builder; set one descriptor at a time, snapshot immutable groups out of it. For big, mostly-stable (bindless) tables.
#include <shaped-graphics/binding/staging_binding_group.hh>
ctx.persistent.create_staging_binding_group(group_layout)  // -> staging_binding_group_handle = shared_ptr<staging_binding_group> (MUTABLE handle); persistent only (+ try_ twin)
ctx.persistent.create_staging_binding_group(layout, n)     // a layout with an unbounded binding: it holds n elements in this group; n >= 1 there, 0 elsewhere
sg::binding_slot            // enum class : u32 — a position in layout->bindings(); NOT a descriptor position (dx12 splits views and samplers into two tables and remaps)
                            //   that indirection is where every set is resolved and bounds-checked; `invalid` is what an unknown name resolves to
                            //   meaningful only for the layout it came from — a foreign slot is in range, wrong and silent, where a wrong NAME is an error message
sbg->slot_of(name)                    // -> binding_slot  THE name lookup, done ONCE; invalid if the layout has no binding of that name
sbg->is_array(slot) / array_size(slot) // -> bool / int — the binding's shape, which decides the setter family and bounds every element index (1 for a scalar)
// the setters NAME the shape and never infer it — a scalar rejects the array family and vice versa; an element index is always an argument, never chosen for you
sbg->set_binding(slot, raw_view)      // void — the one descriptor of a SCALAR binding (a typed view converts); asserts on an array binding
                                      //   no unset_binding: only an ARRAY element can be absent. an empty scalar is a VALUE you set — sg::tlas_view{} is the null AS
sbg->set_array_element(slot, i, raw_view) / unset_array_element(slot, i)      // void — one ARRAY element; i is checked against array_size
sbg->set_array_range(slot, first, span<raw_view const>) / unset_array_range(slot, first, count)  // void — PATCH a subrange; every other element is left alone
sbg->set_array(slot[, first], span<raw_view const>)  // void — REPLACE the whole array: the run lands at `first` (0 by default) and every element it does NOT cover is CLEARED
sbg->unset_array(slot)                // void — clear every element
sbg->set_sampler(slot, sampler) / unset_sampler(slot)  // void — dynamic samplers only (a static one asserts); unset = the default sampler state
sbg->set_sampler_element(slot, i, sampler)             // void — one element of a sampler array; every element starts at the default state
// by NAME (asserts the binding exists) — the one-shot whole-binding calls only; per-element work runs off a resolved slot, which is the point of having one:
sbg->set_binding(name, raw_view) / set_array(name, views) / unset_array(name) / set_sampler(name, sampler) / unset_sampler(name)
sbg->snapshot()                       // -> binding_group_handle — SAME handle while nothing changed since the last one; throws sg::binding_group_exception (+ try_ twin)
                                      // a view set without its feature (float32 on a filterable binding) is never written and fails every snapshot until the binding is replaced whole
                                      //   so is a 0-byte buffer view set on a WRITABLE binding that is no array, until set_binding replaces it
sbg->is_dirty() / sbg->layout()       // -> bool / binding_group_layout_handle const&
                                      // starts FULLY VACANT, but EVERY binding must be set once before the first snapshot (static samplers excepted) — say what it holds,
                                      //   even if that is nothing: unset_array, or an empty range, answers it. array elements themselves may stay vacant
                                      // NOT thread-safe (snapshot() mutates); a taken snapshot is independent — later sets never touch it
                                      // dx12: sets write a private non-shader-visible heap; a dirty snapshot is ONE CopyDescriptorsSimple, a clean one is free
// sg::bindless_array — a bindless view over ONE array binding of a staging group: view identity -> element index. Owns no descriptor.
#include <shaped-graphics/binding/bindless_array.hh>
sg::bindless_array::for_binding(ctx, sbg_handle, name)  // -> bindless_array (by value); KEEPS the group handle; asserts the binding exists and is an ARRAY; CLEARS it (which also counts as setting it)
//   MOVE-CONSTRUCTIBLE ONLY: no copy, no assignment — the scopes hold a reference to their state and an assignment could not rebind them. One array per binding.
// TWO scopes, picked by HOW LONG the index must stay true (state is shared, so copies/moves agree — no aliasing hazard):
arr.transient.acquire(raw_view)   // -> sg::bindless_index (enum class : u32) — valid ONLY for the epoch it was acquired in; re-acquire the working set every epoch
                                  //   same view -> SAME index, O(1), no descriptor touched; a miss writes exactly ONE staging descriptor
                                  //   a full array reclaims EVERY index not acquired this epoch at once; all-current-epoch = the working set exceeds the count -> asserts
arr.transient.release(raw_view)   // the caller will not acquire it again: frees its element NOW, or at a later epoch's first acquire or release if this one acquired it (neither ever → held until the array dies)
                                  //   an element left alone holds its view, and so its RESOURCE, until the array fills — release a texture you replaced
arr.persistent.acquire(raw_view)  // -> sg::bindless_element_handle (shared_ptr<bindless_element const>) — pinned; the index outlives the epoch
                                  //   THE ONLY index you may write into GPU memory that outlives an epoch (a material buffer above all)
                                  //   re-acquiring a held view returns the SAME handle; the refcount IS the pin
                                  //   last handle out frees the slot + clears the descriptor — unless it was ALSO acquired transiently this epoch, which defers it to the next sweep
h->index() / h->slot()            // -> u32 / binding_slot
// the two return types differ ON PURPOSE: storing a transient index somewhere persistent does not compile
arr.slot() / capacity() / occupied_count() / pinned_count()  // -> binding_slot / u32 / u32 / u32 (capacity IS the binding's count; pins raise the floor the working set fits above)
                            // NO lock here: guarding "my mint is in the snapshot I bound" spans every array over the group, so it belongs to the group's OWNER
                            //   (sv::gpu_resource_manager is that owner in shaped-viewer; it holds the lock and hands out the snapshot)
                            // several arrays over different bindings of one group are independent; access declaration is the CONSUMER's (declare_array_*_access)

// recording (on a command_list, via the cmd.compute scope):
cmd.compute.bind_pipeline(pipeline)      // void — active pipeline (caches its workgroup size + bound pipeline layout)
cmd.compute.bind_group(group_index, group) // void — bind a binding_group at slot `group_index` (indexes the pipeline layout's groups; asserts a pinned group's index matches)
cmd.compute.dispatch_groups(x, y, z)     // void — dispatch x*y*z workgroups; each count ASSERTS <= sg::max_dispatch_groups_per_dimension (65535)
cmd.compute.dispatch_threads(x, y, z)    // void — dispatch ceil(threads / workgroup_size) groups per axis, under the same 65535 cap: nothing splits a larger 1D range
                                         //   a pipeline whose compiler chose its size (is_dispatched_by_threads(), a bare SGL @compute) takes this alone,
                                         //   and its threads past (x, y, z) return; dispatch_groups and indirect ASSERT on it
cmd.compute.dispatch_groups_indirect(args, index = 0)  // void — the group counts buffer<sg::dispatch_args> element `index` holds, read by the GPU at the dispatch
                                         //   sg::dispatch_args { u32 x = 0, y = 1, z = 1 } — a shader's own uint3 struct re-types with reinterpret_as<sg::dispatch_args>()
                                         //   args need buffer_usage::indirect_command_buffer (+ readwrite_buffer for the shader that writes them)
                                         //   each count must be at most 65535 too; larger is undefined, and webgpu skips the dispatch
                                         //   the args must not be bound writable to the same dispatch (webgpu refuses it); bytes: dispatch_groups_indirect_bytes(raw_buffer_handle, offset_in_bytes % 4 == 0)
//   a dispatch or draw asserts where one buffer is bound writable AND read another way (webgpu refuses it); two writable views are fine
auto d = cmd.compute.declare_array_buffer_access(G::arrays::member, elements)  // [[nodiscard]] -> sg::array_access_declaration — in force for EVERY dispatch/trace while `d` lives
cmd.compute.declare_array_texture_access(G::arrays::member, elements) // same for a texture array (elements also carry a layout)
                                                         // G::arrays::member is the sg::buffer_array_binding / sg::texture_array_binding the shader package generates: a typo does not compile
cmd.compute.declare_array_buffer_access("set.name", elements)  // by reflection name, for a layout no package generates (reflected, hand-written)
                                                         //   ASSERTS at the declare unless a layout this context holds has a buffer (texture) array of that name
                                                         // (scalar bindings are inferred; arrays can't be — declare them; cmd.raytracing and cmd.raster have the same pairs)
                                                         // an array the code indexes and nobody declared LOGS and gets a global barrier; one it never indexes needs none
d.withdraw();                                            // ends it now; destroying it does the same. Move-only; a moved-from one ends nothing; ending one never asserts
                                                         // compute + raytracing are one bind point; a pipeline/group rebind ends nothing; an op binding no such array leaves it dormant
                                                         // once applied, a later op reading the array at stages and access it already applied skips the element work
                                                         //   GOTCHA: the write counter is per LIST — a write to any resource any application tracked ends EVERY application,
                                                         //   and an op at new stages or access re-applies once
                                                         // a submitted or dropped list ends its declarations silently; a value outliving it then does nothing

// raster_pipeline — a graphics PSO. Owns its shaders; formats/state baked in. Draws via cmd.raster (above).
//   bind_pipeline ASSERTS the rendering's color count/formats, depth format and sample count equal pipeline.target_formats()
sg::raster_pipeline_description   // { pipeline_layout_handle layout; compiled_shader vertex_shader; optional<compiled_shader> fragment_shader;
                                  //   optional<compiled_shader> tessellation_control_shader/tessellation_evaluation_shader (both-or-neither, need patch_list); optional<compiled_shader> geometry_shader;
                                  //   optional<compiled_shader> mesh_shader, task_shader (need mesh_shader; mesh replaces vertex stage + vertex input; one view);
                                  //   vertex_input_layout vertex_input; primitive_topology topology=triangle_list; int patch_control_points=0 (1..32, patch_list only); rasterization_state; depth_stencil_state;
                                  //   small_vector<color_target_state,8> color_targets; pixel_format depth_stencil_format=undefined; int sample_count=1;
                                  //   int view_count=1 (>1 needs view_instancing: view i into layer i, SGL's @view_index; dx12 caps it at 4, metal at what the device amplifies);
                                  //   pinned_data cached_pipeline={}; string target_set }
                                  //   depth/stencil state with no depth_stencil_format warns at creation: it would draw without either
                                  //   creation refuses a stage whose reflection does not fit `layout` (sg::describe_layout_misfit, binding/layout_fit.hh),
                                  //   and a fragment shader's color_output_count (at most color_targets; the rest need an empty write_mask) and target_set; an empty target_set takes the shader's
                                  //   every pipeline kind refuses a stage whose required_features the device lacks, naming the feature (ctx.missing_features asks first)
sg::color_target_state            // { pixel_format format; optional<blend_state> blend={}; color_write_mask write_mask=color_write_mask_all }  — one color target's PSO state
sg::vertex_input_layout           // { small_vector<vertex_input_slot,8> slots; vector<vertex_attribute> attributes }; static create<Vs...>() derives one slot per type
                                  //   via a sg::vertex_layout_of<V> specialization (static vertex_type_layout get()). vertex_attribute { string semantic; u32 semantic_index; vertex_attribute_format format; isize offset; int slot }
// state vocab (backend-neutral enums; primitive_topology.hh / rasterization_state.hh / blend_state.hh / depth_stencil_state.hh):
//   primitive_topology {point_list,line_list,line_strip,triangle_list,triangle_strip,patch_list}  fill_mode{solid,wireframe}  cull_mode{none,front,back}  front_face{counter_clockwise,clockwise}
//   blend_factor (incl. constant / one_minus_constant, read from cmd.raster.set_blend_constants per draw) / blend_op / color_channel {r,g,b,a} with color_write_mask = cc::flags<color_channel> and color_write_mask_all  stencil_op  depth_stencil_state reuses sg::compare_op (from sampler.hh)
//   depth_stencil_state { depth_test, depth_write, depth_compare, stencil_test, stencil_read_mask, stencil_write_mask, stencil_front, stencil_back }
//   blend presets: sg::blend_alpha, sg::blend_premultiplied_alpha, sg::blend_additive — opaque is an unset `blend`
//   vertex_attribute_format {f32,vec2f,vec3f,vec4f, i32.., u32.., rgba8_unorm, rgba8_uint}   index_format {uint16, uint32}
raster_pipeline.cached_pipeline_data()  // -> pinned_data<byte const> — serialized PSO blob; persist + feed back via desc.cached_pipeline (empty if unsupported)
// Access is inferred from each op (upload⇒copy_write, dispatch⇒what the pipeline's FOOTPRINT says its code does to each view);
// an untouched binding costs no barrier, a mut buffer only loaded is storage_read. No public declare_access; only array elements are declared.
// pipeline.footprint() / compiled_shader.footprint (exact from SGL, reflected from DXC, none = every writable view written).
// Concurrent command lists are fine — each takes a tracking slot. See docs/concepts/barriers.md.
```

### cached layouts + pipelines — the built-in cache  (ctx.cached / pipeline_cache)

```cpp
#include <shaped-graphics/context/cached.hh>   // (via context.hh) — the ctx.cached scope
#include <shaped-graphics/context/pipeline_cache.hh>   // the cache itself
// Every context has a built-in pipeline_cache (default in-memory tiers installed). "acquire" = get-or-create.
ctx.cached.acquire_binding_group_layout(span<binding const>, static_samplers={}) // -> binding_group_layout_handle  SYNC; (bindings, static_samplers) keyed => one shared handle
ctx.cached.acquire_pipeline_layout({.groups={gl0, ...}})       // -> pipeline_layout_handle  SYNC; keyed on the ordered group-layout identities => one shared handle
ctx.cached.acquire_compute_pipeline({.shader=, .layout=})      // -> sg::async_compute_pipeline  async PSO build; identical (shader, pipeline layout) => one node
                                                               //   drive: cc::async_blocking_get(p) -> compute_pipeline_handle; or poll p->is_ready()/try_value()
ctx.cached.acquire_raster_pipeline(raster_desc)               // -> sg::async_raster_pipeline  async PSO build; keyed on all shaders + layout + vertex input + every fixed-function state
ctx.cached.acquire_raster_pipeline(source, parts, customize)  // any sg::raster_pipeline_source: `source.description(ctx, parts, customize)` is acquired
                                                              //   — a generated SGL pipeline is one: acquire_raster_pipeline(shaders::cube::pipeline, {.color = f})
                                                              //   parts is `S::open`, not deduced, so a braced {.field = …} works; customize edits the description last
ctx.cached.acquire_raster_pipeline(shared_async<desc>)       // the same once a description arrives; its failure is the result's
                                                               //   NOT keyed on .cached_pipeline — that blob only accelerates a build
ctx.cached.acquire_raytracing_pipeline(rt_desc)               // -> sg::async_raytracing_pipeline  async state-object build; keyed on all shaders + layout + limits
ctx.cached.cache()                                             // -> pipeline_cache&  to install extra tiers / run bookkeeping
ctx.backlog                                                    // cc::async_backlog — every build above is tracked here, awaited or not
ctx.backlog.start(node);  ctx.backlog.settled()                //   detach work that references ctx HERE; routines.clear() waits for it, a test awaits settled()
// keys = hash128 over the logical args (group layout: bindings + static samplers; pipeline layout: its groups'
//   structural hashes + static samplers + inline constants; compute pipeline: shader bytecode+entry+signature + the
//   pipeline layout's structural hash).
// COMPUTE + RAYTRACING take the layout STRUCTURALLY, never the handle address -> identical layouts built independently
//   dedup, and the key still names the same thing in the next process, which is what the persistent tier needs.
//   Acquiring the layout through the cache is convenience for those two, not a precondition for dedup.
// RASTER takes the layout's ADDRESS, so acquire it through the cache or two identical layouts miss each other.
//   In-memory only today; it would have to go structural before raster PSOs could be persisted.
ctx.cached.cache().set_blob_cache(&c)   // persistent 2nd tier: serialized PSO blobs surviving across RUNS (bcache::blob_cache*)
// SC_SG_COLD=pipelines|shaders|all (comma-combined) runs that tier, and/or the shader compilers' tiers, cold: neither read nor written (context/cold_caches.hh)
                                        // defaults to bcache::default_cache(); nullptr = off. Keyed on adapter + driver too
                                        // The build PARKS on the store: with no ambient scheduler and no worker scope, the tier
                                        //   is skipped and the pipeline is built plainly
                                        // Drive with cc::async_blocking_get — it resumes on an ambient-scheduler worker, and
                                        //   without threads it sweeps cc::thread_pump_all() rather than sleeping
cc::thread_pump_all()                   // -> bool; one cycle of every semantic thread with no OS thread of its own
                                        // sg has NO pump of its own: an unthreaded actor registers itself, so blocking is enough
                                        // one atomic load WITH threads, so call it unconditionally
// Threading: free-threaded. Layouts deduplicate under the cache's lock; a build runs on ctx.device_home() where
// there is one, and on a pool worker otherwise (dx12 / vulkan creates are free-threaded).
pipeline_cache pc;                                            // standalone use (acquire_* take a context&)
pc.acquire_binding_group_layout(ctx, bindings);  pc.acquire_pipeline_layout(ctx, {.groups={gl}});  pc.acquire_compute_pipeline(ctx, desc);
pc.add_default_in_memory_providers(max=4096);  pc.add_binding_group_layout_provider(p);  pc.apply_bookkeeping();
```

## Ray Tracing

Acceleration structures and ray-tracing pipelines.

### acceleration structures — ray-tracing blas / tlas  (see docs/concepts/acceleration-structures.md)

```cpp
#include <shaped-graphics/raytracing/acceleration_structure.hh>   // resources + input structs (also via command_list/raytracing.hh)
sg::blas_handle   // std::shared_ptr<sg::blas const>   — bottom-level (one mesh's triangles or AABBs); persistent
sg::tlas_handle   // std::shared_ptr<sg::tlas const>   — top-level (instances of blas); a tlas keeps its blases alive
// input structs (value types; build-input buffers need buffer_usage::accel_structure_build_input):
sg::blas_triangles { vertices(float3), vertex_count/stride/offset; optional indices+count+offset+index_type;
                     optional transform buffer(3x4 row-major)+offset; is_opaque=true;
                     vector<blas_pose> later_poses — at most one, the vertices at time 1; moving, needs ray_tracing_motion_blur;
                     span<byte const> cpu_vertices/cpu_indices/cpu_transform — what those buffers hold, for software_trace }
sg::blas_pose      { vertices(laid out as blas_triangles::vertices), offset_in_bytes, cpu_vertices }
sg::blas_aabbs     { aabbs(6 floats each), aabb_count/stride/offset; is_opaque=true; cpu_aabbs }
sg::tlas_instance  { blas_handle blas; float transform[12] ROW-MAJOR 3x4 (transform[r*4+c], not tg col-major);
                     u32 instance_id:24; u32 hit_group_offset:24; u8 mask=0xFF; instance_cull_mode; optional opaque_override;
                     optional<fixed_array<float, 12>> transform_at_end — moving, needs ray_tracing_motion_blur }
sg::tlas_instance_ref  // tlas_instance with `blas const* blas` BORROWED, for build_transient_tlas; tlas_instance::borrowed() makes one, .held() turns it back
sg::accel_build_flag    // fast_trace(default)/fast_build/allow_update/allow_compaction/software_trace/minimize_memory
                        // software_trace: dx12/vulkan also write the software walk's structure, from the cpu_* spans; what moves needs it
sg::accel_build_flags   // cc::flags<accel_build_flag> — a set of them; combine with |, test with .has()
sg::index_format        // uint16 | uint32  — index-buffer element width (shared with draw's bind_index_buffer)
sg::index_size_in_bytes(format)          // -> 2 | 4
sg::index_buffer_offset_alignment        // 4 — portable floor an index fetch must start on
sg::is_aligned_index_fetch(fmt, off, i)  // -> bool; the rule over (view offset + first index)
sg::instance_cull_mode  // back(default) | front | none
// opacity micromaps — sg::feature::opacity_micromap only (raytracing/micromap.hh):
sg::micromap_handle     // std::shared_ptr<sg::micromap const> — persistent; a blas built from it holds it
sg::micromap_triangles  { states buffer+offset (2 bits a micro-triangle, lowest first); descriptors buffer+offset;
                          vector<micromap_usage> usage }  // both buffers accel_structure_build_input, 256-byte aligned at the offset
sg::micromap_descriptor { u32 states_offset_in_bytes; u16 subdivision_level; micromap_format format }  // 8 bytes, both APIs' record
sg::micromap_usage      { u32 count; u32 subdivision_level; micromap_format format }  // CPU-side counts both APIs size the build from
sg::micromap_format     // two_state = 1 | four_state = 2
sg::micromap_state      // transparent 0 | opaque 1 | unknown_transparent 2 | unknown_opaque 3
sg::micromap_special_index  // fully_transparent -1 | fully_opaque -2 | fully_unknown_transparent -3 | fully_unknown_opaque -4
// blas_triangles gains: micromap, micromap_indices (+offset, micromap_index_type), micromap_usage_counts (empty = the micromap's own)

// recording (on a command_list, via the cmd.raytracing scope). Sizes+allocates the persistent result from a
// prebuild query, records the build with transient scratch, returns a persistent handle. Throws sg::allocation_exception.
cmd.raytracing.is_supported()                    // bool — ray_query OR raytracing_pipeline, i.e. structures build here; gate on the feature you trace with
cmd.raytracing.build_blas(span<blas_triangles const>, flags=fast_trace, int hit_record_stride=1, allocation_info storage={})  // -> blas_handle
cmd.raytracing.build_blas(span<blas_aabbs const>,     flags=fast_trace, int hit_record_stride=1, allocation_info storage={})  // -> blas_handle  (triangles OR aabbs)
cmd.raytracing.build_blases(span<blas_build const>)  // -> vector<blas_handle>: many triangle BLASes the GPU builds side by side;
                                                   // blas_build = {geometries, flags, hit_record_stride, storage}, as build_blas takes them
// storage: dedicated by default; placed in a memory_heap as a buffer of accel_structure_storage is, sized by
ctx.blas_build_sizes_for(span<blas_triangles|blas_aabbs const>, flags=fast_trace)  // -> blas_build_sizes{storage_in_bytes, build_scratch_in_bytes, update_scratch_in_bytes}; any thread
// a placement is the caller's until the blas is released: blas->add_finalizer(f) runs f once it is free to place again (webgpu ignores placements)
// GOTCHA: dedicated storage is nearly all a build's CPU cost (3.5 ms dx12 on Intel Arc, 90 µs vulkan; ~6 µs placed): place a blas rebuilt every frame
cmd.raytracing.refit_blas(blas, span<blas_triangles|blas_aabbs const>)  // in place, handle kept, ~2.5 µs CPU; built with allow_update, no software_trace;
                                                   //   the build's layout (counts, stride, formats, flags, micromap) asserted, index contents not;
                                                   //   a tlas built before it asserts when traced: build_tlas again; webgpu rebuilds into its region
blas->compacted_size_in_bytes()                    // -> optional<isize>: built with allow_compaction, once the build ran and its size downloaded
                                                   //   (an epoch or so); empty before, and always on webgpu
cmd.raytracing.compact_blas(blas, storage = {})    // -> blas_handle: a new BLAS of that size, the source untouched: swap it in, drop the source;
                                                   //   keeps geometries, flags, stride, micromaps (refit still works); no software_trace
//   hit_record_stride = shader-table records per geometry = the ray count of the pipelines that trace it;
//   metal bakes it (geometry g's offset = g*stride), dx12/vulkan take the multiplier per TraceRay and ignore it
cmd.raytracing.build_tlas(span<tlas_instance const>,  flags=fast_trace)  // -> tlas_handle  (each blas must be built first)
cmd.raytracing.build_tlas(instances, flags, lifetime_scope::transient)  // a TLAS rebuilt every frame: storage from ctx.transient, expires with its epoch (dx12, vulkan); tlas->scope()
cmd.raytracing.build_transient_tlas(span<tlas_instance_ref const>, flags=fast_trace)  // the same, its blases BORROWED: each alive through the call only; no refcount per blas (inst.borrowed())
cmd.raytracing.build_tlas(instances, gpu_tlas_instances{records, offset, count, tables}, flags, scope)
                                                   // + `count` accel.tlas_instance records a shader wrote, after the host's:
                                                   //   record j is instance instances.size() + j; one naming no BLAS is inactive;
                                                   //   holds every blas of `tables`; records need copy_src; unchecked by hit_record_checks;
                                                   //   needs sg::feature::gpu_written_tlas (dx12, vulkan, metal). build_transient_tlas takes it too;
                                                   //   sizeof(gpu_tlas_instance) is the platform's: 80 on Apple, 64 elsewhere.
                                                   //   GOTCHA: only a constructed accel.tlas_instance is portable; hand-written bytes are one API's
cmd.raytracing.build_micromap(micromap_triangles, allocation_info storage={})  // -> micromap_handle; ASSERTS without sg::feature::opacity_micromap, as does a blas naming one
ctx.micromap_build_sizes_for(micromap_triangles)  // -> micromap_build_sizes{storage_in_bytes, build_scratch_in_bytes}; sizes a placement as for a blas
ctx.persistent.create_partitioned_tlas({.instance_capacity, .partition_count, .max_instances_per_partition,
                                        .max_global_instances, .allows_partition_translation, .flags})
                                                   // -> partitioned_tlas_handle, a tlas: empty, built by its first update;
                                                   //    needs sg::feature::partitioned_tlas (vulkan's NV extension; dx12's preview Agility SDK)
cmd.raytracing.update(ptlas, {.writes, .updates, .clears, .translations})
                                                   // in place; a slot once per update; ptlas_write{index, partition, tlas_instance},
                                                   // ptlas_update{index, blas, hit_group_offset}, ptlas_translation{partition, xyz};
                                                   // sg::global_partition for what moves every frame. GOTCHA: vulkan traces one
                                                   // by address, which SGL writes on both routes; a package's own HLSL sees
                                                   // the null structure
ctx.persistent.create_blas_table(span<blas_handle const>)
                                                   // -> blas_table_handle: holds them; table->view() binds as buffer[accel.blas_ref];
                                                   //    needs partitioned_tlas or gpu_written_tlas
ctx.persistent.create_blas_slots(capacity)          // -> blas_slots_handle: a table changing a slot at a time, for BLASes that stream;
                                                   //    ctx must outlive it; one thread owns it; same features as create_blas_table
slots->assign(cmd, blas) / replace(cmd, slot, blas) / release(cmd, slot)
                                                   // u32 slot / its new blas (compaction) / freed; each write recorded on cmd;
                                                   // a released slot reads as no_blas and is reused only after its epoch completed
slots->view(); slots->table(); slots->at(slot)    // buffer[accel.blas_ref] by slot; a blas_table holding what is assigned now,
                                                   // which build_tlas's and update_indirect's `tables` take; the slot's blas or null
cmd.raytracing.update_indirect(ptlas, {.writes, .updates, .translations, .tables})
                                                   // records a shader wrote (SGL's `use accel`), each indirect_records
                                                   // {records, offset, max_count, count, count_offset}; sg copies each u32 count
                                                   // into the operation it writes. gpu_ptlas_write is opaque: only a shader fills one
cmd.raytracing.build_clusters(span<cluster_triangles const>{vertices, vertex_count, indices, triangle_count, cluster_id,
                                                            geometry_index, is_opaque, ...}, flags=fast_trace)
                                                   // -> cluster_set_handle: immutable, <= 256 triangles and vertices a cluster;
                                                   //    needs sg::feature::clustered_geometry (vulkan's NV extension; dx12's preview Agility SDK)
cmd.raytracing.build_cluster_blas(set, span<cluster_range const>{first, count}, flags, hit_record_stride=1)
                                                   // -> vector<blas_handle>, one per contiguous range, each holding the set
ctx.persistent.create_cluster_pool({.max_clusters, .max_total_triangles, .max_total_vertices, .max_triangles_per_cluster,
                                    .max_vertices_per_cluster, .max_geometry_index, .index_type, .flags})
                                                   // -> cluster_pool_handle: a cluster_set rebuilt in place; generation()
ctx.persistent.create_buffer_table(span<raw_buffer_handle const>)
                                                   // -> buffer_table_handle: table->view() binds as buffer[accel.buffer_ref]
cmd.raytracing.build_clusters_indirect(pool, {.clusters = indirect_records{...}, .tables})
                                                   // accel.clas_triangles records a shader wrote; bumps the generation, so
                                                   // a BLAS built before is_stale() and a tlas build asserts on it;
                                                   // so does a dispatch through a tlas built earlier (hit_record_checks)
// blas/tlas: size_in_bytes(); build_scratch_size_in_bytes()/update_scratch_size_in_bytes();
//   geometry_count()/instance_count(); build_flags(); allows_update(); is_expired()/is_valid()/expire()/add_finalizer().
// blas.geometry()           // -> sg::blas_geometry — triangles | aabbs
// blas.hit_record_stride()  // -> int, as build_blas was given it
// NO storage(): a built structure is a buffer on DXR and a resource of its own on Metal, so the base holds no handle to it.
//   dx12, vulkan and metal all real (dx12 on WARP).
//   webgpu: a polyfill — every blas/tlas is a region of ONE storage buffer per context (<= 128 MiB), a BVH over the primitive
//   order (no spatial sort); flags change nothing; a pipeline layout binds at most 16 structures (group 3, bindings 17/18)
//   metal: a tlas also keeps each instance's hit_group_offset in a buffer, which dispatch_rays binds for the kernel (MSL buffer 5)
tlas.as_view()  // -> tlas_view — bind the TLAS as HLSL RaytracingAccelerationStructure (inline RayQuery, or a full TraceRay pipeline)
```

### raytracing pipeline + shader table + dispatch_rays  (dx12, vulkan, metal — not webgpu; see docs/concepts/raytracing-pipeline.md)

```cpp
#include <shaped-graphics/raytracing/raytracing_pipeline.hh>
#include <shaped-graphics/raytracing/raytracing_shader_table.hh>
// each RT shader is its own single-entry lib_6_x compiled_shader (stage raygen/miss/closest_hit/any_hit/intersection/callable)
sg::hit_shader { optional<compiled_shader> closest_hit, any_hit, intersection; }  // intersection present ⇒ procedural hit group
                                                   // all three absent ⇒ empty triangle group: accepts every hit, runs nothing
sg::raytracing_pipeline_description { pipeline_layout_handle layout;              // global root signature (one, no local root sigs)
    vector<compiled_shader> raygen_shaders, miss_shaders, callable_shaders; vector<hit_shader> hit_shaders;
    u32 max_recursion_depth=1; isize max_payload_size=0, max_attribute_size=8; pinned_data cached_pipeline; }
//   phase 1 — register in the pipeline, returns a *_shader_handle:
desc.add_raygen_shader(compiled_shader)  // -> raygen_shader_handle    (also add_miss_shader / add_callable_shader)
desc.add_hit_shader(hit_shader)          // -> hit_shader_handle
ctx.uncached.create_raytracing_pipeline(desc)      // -> raytracing_pipeline_handle (throws; sync escape hatch)
ctx.cached.acquire_raytracing_pipeline(desc)       // -> async_raytracing_pipeline  (memoized, async build)

sg::raytracing_shader_table_description { raytracing_pipeline_handle pipeline;
    vector<raygen_shader_handle> raygen; vector<miss_shader_handle> miss; vector<hit_shader_handle> hit; vector<callable_shader_handle> callable;
    int ray_count=1; }                             // ray types tracing through it; trace r uses contribution r, multiplier ray_count
//   phase 2 — place a handle in the table, returns a *_index (what HLSL TraceRay / dispatch_rays address):
tbl.add_raygen_shader(raygen_shader_handle)  // -> raygen_index         (also add_miss_shader / add_hit_shader / add_callable_shader)
tbl.add_hit_row(span<hit_shader_handle const>)  // -> sg::hit_row — ray_count consecutive hit records; size must == ray_count
                                                //   mixes freely with add_hit_shader; a group may repeat within and across rows
ctx.uncached.create_raytracing_shader_table(tbl)   // -> raytracing_shader_table_handle (persistent, uncached, ties to one pipeline)
table.offset_of(hit_row)   // -> u32 — the tlas_instance::hit_group_offset for that row; geometry g reads offset + g*ray_count + r
table.ray_count()  table.hit_records()   // -> int / span<hit_shader_handle const> (the group behind each hit record)

// recording (on a command_list, via cmd.raytracing). Binds through the compute root signature.
cmd.raytracing.bind_pipeline(raytracing_pipeline const&)          // void — sets the DXR state object + global root signature
cmd.raytracing.bind_group(int group_index, binding_group const&) // void — like compute; bind a tlas here (surfaces accel_read)
cmd.raytracing.dispatch_rays(table, raygen_index, w, h=1, d=1)   // void — traces w*h*d rays (product <= 2^30)
//   under ctx.hit_record_checks() (default ON where CC_ASSERT is compiled in, OFF in release): every instance of every bound tlas is checked against the records it reaches
//   (exists; procedural iff its blas holds AABBs; stride == ray_count for a blas of 2+ geometries) — LOGS an error once per table+tlas per list, never asserts.
//   a record PAST THE TABLE's end SKIPS the dispatch (logged; every later dispatch of that pair in the list too) — metal can fault the GPU on it.
//   a record of the wrong kind logs and still dispatches.
//   assumes every trace's multiplier == ray_count; hand-written HLSL passing another (e.g. 0) sets ctx.set_hit_record_checks(false)
//   Sees only tlases built and groups (staging groups included) created while the checks were on.
//   metal: ONE tlas per dispatch (the first bound one's hit-group offsets; a second logs a warning);
//   an empty closest-hit slot is no function there, so a kernel must not call it (slib fills SGL's)
// an SGL `@raytracing pipeline` generates all of the above — slib's docs/raytracing-pipelines.md
```

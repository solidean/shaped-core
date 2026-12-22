# Migrating from Direct3D 12

What you would write against D3D12, and what shaped-graphics has instead — one mapping per line, the D3D12 spelling on the left.
It exists for the search you were about to run: grep for the D3D12 name you know, and the line it lands on names ours.
Much of D3D12 has no line of its own because sg does it for you: barriers, descriptor heaps, command allocators, fences, query heaps.
Those lines say so, and name what you write instead.
The [cheat sheet](../cheat-sheet.md) is the full API; this file only maps.
Back to [docs](_index.md).

## Device and context

`#include <shaped-graphics/backends/dx12/dx12_context.hh>` creates one; everything after that is `sg::context`, the same on every backend.
The dx12 factory and its config live in the backend library, under `backends/dx12/`.

```cpp
D3D12CreateDevice                         -> create_dx12_context(dx12_config)        // -> cc::result<sg::context_handle>; the factory is per backend
ID3D12Device                              -> sg::context                             // held as sg::context_handle; outlives every list and resource it made
IDXGIFactory::EnumAdapters1               -> enumerate_dx12_adapters()               // pass the chosen adapter's luid as dx12_config adapter_luid
D3D_FEATURE_LEVEL                         -> dx12_config minimum_feature_level       // 11_0 by default
ID3D12Debug::EnableDebugLayer             -> dx12_config activate_global_debug_layer // process-wide, one-way, and only before the first device
DRED (ID3D12DeviceRemovedExtendedDataSettings) -> dx12_config enable_dred           // breadcrumbs land in device_loss_reason
ID3D12Device::CheckFeatureSupport         -> ctx.supports(sg::feature::ray_query)    // coarse features; ctx.supported_features() lists them all
D3D12_FEATURE_DATA_D3D12_OPTIONS5 RaytracingTier -> ctx.supports(sg::feature::raytracing_pipeline) // ray_query is the other half
DXGI_ADAPTER_DESC1                        -> ctx.metrics.adapter()                   // sg::adapter_info; driver_version is opaque, compare only
IDXGIAdapter3::QueryVideoMemoryInfo       -> ctx.metrics.query_gpu_memory()          // budget is this process's, not the board's
ID3D12Device::GetDeviceRemovedReason      -> ctx.is_device_lost();  ctx.device_loss_reason()  // sticky; submits then throw sg::device_lost_exception
ID3D12Object::SetName / SetPrivateData    -> buf.set_debug_name(name)                // textures too; tex.set_debug_name(name)
the native ID3D12Device / ID3D12CommandQueue -> dx12_context device() and queue()    // only on the concrete dx12 context
```

## Queues, submission and fences

There is one direct queue you never name, plus a copy queue behind `ctx.upload`, `ctx.download` and `ctx.stream`.
A fence value is an `sg::epoch`, and sg signals and retires it.

```cpp
ID3D12Device::CreateCommandQueue          -> none: the context owns its queues
D3D12_COMMAND_LIST_TYPE_COPY queue        -> ctx.upload.bytes_to_buffer(buf, pinned)  // or ctx.download / ctx.stream; ordered against your lists for you
D3D12_COMMAND_LIST_TYPE_COMPUTE (async compute) -> none: compute records into the one list
ID3D12CommandQueue::ExecuteCommandLists   -> ctx.submit_command_list(cc::move(cmd))  // one list per call; -> sg::submission_token
ID3D12Device::CreateFence                 -> none: an epoch is the fence value
ID3D12CommandQueue::Signal (per frame)    -> ctx.advance_epoch()                     // never waits; bound the depth below
ID3D12Fence::GetCompletedValue            -> ctx.completed_epoch()                   // or ctx.is_submission_complete(token) for one list
ID3D12Fence::SetEventOnCompletion + WaitForSingleObject -> co_await ctx.epoch_completion(e)  // no blocking spelling; cc::async_blocking_get if you must
frame-latency throttle on a fence         -> co_await ctx.epochs_in_flight_completion(n)  // or ctx.try_advance_epoch(n), which declines instead
wait for GPU idle (flush)                 -> co_await ctx.idle_completion()          // also drains every transfer
deferred release after the fence passes   -> ctx.defer_until_retired(fn)             // sg resources defer themselves; this is for foreign state
```

## Heaps and buffers

Resource creation lives on a lifetime scope: `ctx.persistent` for what outlives the frame, `ctx.transient` for what expires at `advance_epoch`.
There is no CPU-mapped buffer: bytes reach the GPU through an upload and come back as a future.

```cpp
ID3D12Device::CreateCommittedResource (buffer) -> ctx.persistent.create_buffer<T>(count, usage)  // -> sg::buffer<T>; throws sg::allocation_exception
D3D12_RESOURCE_DESC (buffer)              -> size plus sg::buffer_usages             // usage named by operation: readwrite_buffer, indirect_command_buffer, ...
D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS (buffer) -> sg::buffer_usage readwrite_buffer
CreateCommittedResource + upload heap copy -> ctx.persistent.create_buffer_from_data(range, usage)  // filled through ctx.upload, no command list
per-frame upload heap ring                -> ctx.transient.create_buffer_from_data(cmd, range, usage)  // uploaded inline into cmd
D3D12_HEAP_TYPE_UPLOAD + ID3D12Resource::Map -> cmd.upload.data_to_buffer(buf, range)  // or ctx.upload for off-frame; no mapping exists
D3D12_HEAP_TYPE_READBACK + Map            -> cmd.download.data_from_buffer(buf)      // -> sg::data_future<T>; co_await df.data() after submitting
ID3D12Device::CreateHeap                  -> ctx.persistent.create_memory_heap(size)  // heap of buffers OR of textures
ID3D12Device::GetResourceAllocationInfo   -> h.memory_requirements_for_buffer(size, usage)  // h.memory_requirements_for_texture(desc) for textures
ID3D12Device::CreatePlacedResource        -> h.acquire_allocation_for_buffer(size, usage, offset)  // the sg::allocation_info goes to create_raw_buffer
ID3D12Device::CreateReservedResource      -> none: no tiled or sparse resources
ID3D12Resource::GetGPUVirtualAddress      -> none: bind a view instead
ID3D12Resource::Release                   -> drop the handle, or buf.expire()        // freed once the GPU is done; buf.add_finalizer(fn) runs after
ID3D12GraphicsCommandList::CopyBufferRegion -> cmd.copy.buffer_bytes_region({.src, .dst, .size_in_bytes})  // cmd.copy.buffer_data_region<T> counts elements
ID3D12GraphicsCommandList::CopyResource (buffer) -> cmd.copy.buffer_bytes_region with the whole size
ClearUnorderedAccessViewUint (a buffer)   -> cmd.copy.fill_buffer({.dst, .value})    // native with readwrite_buffer usage, uploaded otherwise
ClearUnorderedAccessViewUint / Float      -> cmd.copy.clear_texture_uint({.texture, .value})  // clear_texture_float for float formats; native with texture_usage::image
```

## Textures and views

A view is a value made from a texture or buffer, and it holds its resource alive; no descriptor is written until it goes into a binding group.

```cpp
CreateCommittedResource (texture)         -> ctx.persistent.create_texture_2d({.format, .width, .height, .usage})  // -> sg::texture_2d; one factory per shape
D3D12_RESOURCE_DESC (texture)             -> sg::texture_description                 // or the shape's own description struct
DXGI_FORMAT                               -> sg::pixel_format                        // restrictive on purpose; BC and norm16 are feature-gated
D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET   -> sg::texture_usage render_target         // depth_stencil, image (UAV), texture (SRV)
D3D12_RESOURCE_DIMENSION_TEXTURE3D / cube / array -> ctx.persistent.create_texture_3d  // create_texture_cube, create_texture_2d_array, create_texture_2d_ms, ...
initial D3D12_RESOURCE_STATES / layout    -> texture_description initial_layout      // derived from usage when unset; dx12 ignores it
ID3D12Device::CreateShaderResourceView (texture) -> tex.as_texture_view({.mips = {.start = 1}})  // -> sg::texture_view; slice views as_texture_2d_view
ID3D12Device::CreateUnorderedAccessView (texture) -> tex.as_image_view<F>({.mip = 0})  // format F is checked; tex.as_any_image_view for a runtime format
ID3D12Device::CreateRenderTargetView      -> tex.as_render_target_view({.mip = 0})   // -> sg::render_target_view; as_render_target_2d_view for one slice
ID3D12Device::CreateDepthStencilView      -> tex.as_depth_stencil_view()             // -> sg::depth_stencil_view
ID3D12Device::CreateConstantBufferView    -> buf.as_constants_buffer()               // 256-byte aligned offset, at most 64 KiB
CreateShaderResourceView (StructuredBuffer) -> buf.as_readonly_buffer()             // stride is sizeof(T)
CreateShaderResourceView (ByteAddressBuffer) -> raw.as_raw_readonly({.offset, .size})
CreateUnorderedAccessView (RWStructuredBuffer) -> buf.as_readwrite_buffer()          // raw.as_raw_readwrite for RWByteAddressBuffer
typed buffer SRV / UAV (Buffer<float4>)   -> none: use a texture or a structured buffer
ID3D12Device::GetCopyableFootprints       -> sg::buffer_texture_row_pitch(format, width)  // pitch a multiple of 256, offset of 512
ID3D12GraphicsCommandList::CopyTextureRegion (buffer to texture) -> cmd.copy.buffer_to_texture({.src, .dst, .src_row_pitch_in_bytes})
CopyTextureRegion (texture to buffer)     -> cmd.copy.texture_to_buffer({.src, .dst, .dst_row_pitch_in_bytes})
CopyTextureRegion (texture to texture)    -> cmd.copy.texture_to_texture({.src, .dst, .region})  // one format both sides, no depth
D3D12_BOX                                 -> sg::texture_region                      // {offset, size}; none = the whole subresource
D3D12CalcSubresource                      -> sg::subresource_index                   // {mip_level, array_layer, aspect}
upload texels through an upload heap      -> cmd.upload.bytes_to_texture(tex, bytes, subresource)  // tightly packed; ctx.upload for off-frame
ID3D12GraphicsCommandList::ResolveSubresource -> none: no multisample resolve yet
```

## Samplers

```cpp
D3D12_SAMPLER_DESC                        -> sg::sampler                             // defaults: trilinear, repeat, no anisotropy
ID3D12Device::CreateSampler               -> sg::named_sampler on create_binding_group  // dynamic: written to a sampler heap for you
D3D12_STATIC_SAMPLER_DESC                 -> sg::named_sampler on create_binding_group_layout  // or sg::bound_sampler on the pipeline layout (dx12 only)
D3D12_FILTER                              -> sg::sampler_filter                      // min_filter, mag_filter, mip_filter each
D3D12_FILTER_ANISOTROPIC                  -> sampler max_anisotropy                  // picks dx12's mip level on every backend
D3D12_TEXTURE_ADDRESS_MODE                -> sg::sampler_address_mode                // no border or mirror-once: WebGPU has neither
D3D12_FILTER_COMPARISON_* + ComparisonFunc -> sampler compare = sg::compare_op
```

## Root signatures, descriptors and bindings

A root signature is an `sg::pipeline_layout` of up to `sg::max_binding_groups` binding-group layouts; a descriptor table is a binding group.
sg owns every descriptor heap, and a binding group is allocated from it on the scope you create it in.

```cpp
D3D12_ROOT_SIGNATURE_DESC / CreateRootSignature -> ctx.cached.acquire_pipeline_layout({.groups = {gl0, gl1}})  // or ctx.uncached.create_pipeline_layout
D3D12SerializeRootSignature               -> none: sg serializes it
D3D12_DESCRIPTOR_RANGE (a descriptor table) -> ctx.cached.acquire_binding_group_layout(bindings)  // -> sg::binding_group_layout
shader register + space                   -> sg::binding index and space             // reflected; hand-written bindings set space = 0
ID3D12ShaderReflection resource bindings  -> sg::compiled_shader bindings            // sg::binding_type replaces D3D_SHADER_INPUT_TYPE
ID3D12Device::CreateDescriptorHeap        -> none: sg owns the heaps                 // sized by dx12_config descriptor_heap_capacity
ID3D12GraphicsCommandList::SetDescriptorHeaps -> none: sg sets them
filling a table (CreateShaderResourceView into a heap slot) -> ctx.persistent.create_binding_group(layout, named_views)  // sg::named_view pairs a name with a view
per-frame descriptor ring                 -> ctx.transient.create_binding_group(layout, named_views)  // expires with its epoch
ID3D12Device::CopyDescriptorsSimple (bindless table) -> ctx.persistent.create_staging_binding_group(layout)  // set one at a time, snapshot() a group
SM 6.6 ResourceDescriptorHeap[i]          -> sg::bindless_array                     // view -> index; persistent indices pin, transient ones last an epoch
SetGraphicsRootSignature / SetComputeRootSignature -> none: bind_pipeline sets it
SetGraphicsRootDescriptorTable            -> cmd.raster.bind_group(index, group)     // cmd.compute.bind_group and cmd.raytracing.bind_group alike
SetGraphicsRoot32BitConstants             -> cmd.raster.set_inline_constants(pod)    // cmd.compute.set_inline_constants alike
SetGraphicsRootConstantBufferView (root descriptor) -> none: bind a constants view in a transient binding group
```

## Pipelines and shaders

sg only consumes compiled shaders; shaped-shader-library compiles HLSL or SGL and hands `acquire(ctx)` the bytecode this context accepts.
`ctx.cached` builds asynchronously and deduplicates; `ctx.uncached` is the blocking escape hatch.

```cpp
D3DCompile / IDxcCompiler3::Compile       -> none in sg: shaped-shader-library (slib) compiles, through ssc::dxc
D3D12_SHADER_BYTECODE                     -> sg::compiled_shader                     // bytecode plus reflected bindings and stage
D3D12_GRAPHICS_PIPELINE_STATE_DESC        -> sg::raster_pipeline_description
ID3D12Device::CreateGraphicsPipelineState -> ctx.cached.acquire_raster_pipeline(desc)  // async; ctx.uncached.create_raster_pipeline blocks
D3D12_COMPUTE_PIPELINE_STATE_DESC         -> sg::compute_pipeline_description        // {.shader, .layout}
ID3D12Device::CreateComputePipelineState  -> ctx.cached.acquire_compute_pipeline(desc)  // async; ctx.uncached.create_compute_pipeline blocks
D3D12_INPUT_LAYOUT_DESC                   -> sg::vertex_input_layout                 // create<Vs...>() derives one from vertex types
D3D12_BLEND_DESC                          -> sg::blend_state per sg::color_target_state  // presets: sg::blend_alpha and friends
D3D12_RASTERIZER_DESC                     -> sg::rasterization_state                 // depth bias lives here, baked into the pipeline
D3D12_DEPTH_STENCIL_DESC                  -> sg::depth_stencil_state
D3D12_PRIMITIVE_TOPOLOGY_TYPE             -> sg::primitive_topology                  // in the description; no dynamic topology
RTVFormats / DSVFormat / SampleDesc       -> color_targets, depth_stencil_format, sample_count  // bind_pipeline asserts they match the open scope
D3DX12_MESH_SHADER_PIPELINE_STATE_DESC    -> raster_pipeline_description mesh_shader and task_shader  // polyfilled where the device has none
ID3D12PipelineState::GetCachedBlob        -> pipeline.cached_pipeline_data()         // feed it back as the description's cached_pipeline
ID3D12PipelineLibrary                     -> ctx.cached.cache().set_blob_cache(&c)   // a persistent tier keyed on adapter and driver
```

## Command lists

A command list is created recording, submitted or dropped once in the epoch it opened in, and never reset.

```cpp
ID3D12Device::CreateCommandAllocator      -> none: sg pools allocators per epoch
ID3D12Device::CreateCommandList           -> ctx.create_command_list()              // -> unique_ptr<sg::command_list>, already recording
ID3D12GraphicsCommandList::Reset          -> none: create a new list each time
ID3D12GraphicsCommandList::Close          -> none: submit closes it
discard a recorded list                   -> ctx.drop_command_list(cc::move(cmd))    // leaving it to go out of scope warns
SetPipelineState (graphics)               -> cmd.raster.bind_pipeline(pipeline)
SetPipelineState (compute)                -> cmd.compute.bind_pipeline(pipeline)
ID3D12GraphicsCommandList::Dispatch       -> cmd.compute.dispatch_groups(x, y, z)    // dispatch_threads(x, y, z) rounds up by the workgroup size
ID3D12GraphicsCommandList::IASetVertexBuffers -> cmd.raster.bind_vertex_buffers({vbuf.as_vertex_buffer()})
ID3D12GraphicsCommandList::IASetIndexBuffer -> cmd.raster.bind_index_buffer(ibuf.as_index_buffer())  // first byte 4-aligned: no odd first index into u16
ID3D12GraphicsCommandList::IASetPrimitiveTopology -> none: the pipeline carries it
ID3D12GraphicsCommandList::RSSetViewports -> cmd.raster.set_viewport(vp)             // set_viewports for several; defaults to the whole target
ID3D12GraphicsCommandList::RSSetScissorRects -> cmd.raster.set_scissor(rect)         // set_scissors for several
ID3D12GraphicsCommandList::OMSetStencilRef -> cmd.raster.set_stencil_reference(ref)
ID3D12GraphicsCommandList::OMSetBlendFactor -> cmd.raster.set_blend_constants(rgba) // zero until set, per rendering scope
ID3D12GraphicsCommandList::DrawInstanced  -> cmd.raster.draw({.vertex_range, .instance_range})
ID3D12GraphicsCommandList::DrawIndexedInstanced -> cmd.raster.draw_indexed({.index_range, .instance_range, .vertex_offset})
ID3D12GraphicsCommandList6::DispatchMesh  -> cmd.raster.draw_mesh_tasks(x, y, z)
ID3D12Device::CreateCommandSignature      -> none: the indirect call picks it
ExecuteIndirect (D3D12_DRAW_INDEXED_ARGUMENTS) -> cmd.raster.draw_indexed_indirect(args, first, count)  // records are sg::draw_indexed_args
ExecuteIndirect with a count buffer       -> cmd.raster.draw_indexed_indirect_count(args, count, max_count)
ExecuteIndirect (D3D12_DRAW_ARGUMENTS)    -> none: no non-indexed indirect draw, draw indexed
ExecuteIndirect (D3D12_DISPATCH_ARGUMENTS) -> cmd.compute.dispatch_groups_indirect(args, index)  // records are sg::dispatch_args
ExecuteIndirect (D3D12_DISPATCH_MESH_ARGUMENTS) -> cmd.raster.draw_mesh_tasks_indirect(args, first, count)
PIXBeginEvent / BeginEvent / EndEvent     -> auto m = cmd.debug_marker(name)         // the event ends with `m`; PIX's ANSI form, no WinPixEventRuntime
PIXSetMarker / SetMarker                  -> cmd.insert_debug_marker(name)
```

## Barriers

Every barrier is inferred: from each op, and from what the pipeline's footprint says its shaders do to each binding.
Only arrays indexed in a shader are declared, because no binding says which element is touched.

```cpp
ID3D12GraphicsCommandList::ResourceBarrier -> none: sg places barriers itself
D3D12_RESOURCE_BARRIER_TYPE_TRANSITION    -> none: textures move between layouts as ops need them
D3D12_RESOURCE_BARRIER_TYPE_UAV           -> none: inferred from the pipeline's footprint
D3D12_RESOURCE_BARRIER_TYPE_ALIASING      -> none: placed resources are not aliased
ID3D12GraphicsCommandList7::Barrier (enhanced barriers) -> none: dx12 emits enhanced barriers for you
D3D12_RESOURCE_STATES / D3D12_BARRIER_LAYOUT -> sg::texture_layout                   // read-only vocabulary, except as a target below
leave a texture in a state for the next user -> cmd.ensure_layout(tex, sg::texture_layout::shader_texture)
transition before a copy-queue upload     -> cmd.prepare_for_async(tex, sg::async_direction::upload)  // only after a list moved it
UAV barrier around a bindless array       -> cmd.compute.declare_array_buffer_access(G::arrays::member, elements)  // declare_array_texture_access for textures
barriers before a render pass             -> cmd.raster.prepare_group(pipeline, index, group)  // before render_to, so no barrier splits the pass
recording raw D3D12 into an sg list       -> dx12_native_scope::open(cmd, textures, buffers)  // declare everything it touches; backends/dx12 header
```

## Render passes

```cpp
ID3D12GraphicsCommandList::OMSetRenderTargets -> cmd.raster.render_to({.color_targets, .depth_stencil_target})  // -> sg::rendering_scope, ends at scope exit
ID3D12GraphicsCommandList4::BeginRenderPass -> cmd.raster.render_to(info)            // sg::rendering_info; manual.begin_rendering by hand
ID3D12GraphicsCommandList4::EndRenderPass -> none: the scope ends it                 // or cmd.raster.manual.end_rendering()
ClearRenderTargetView                     -> rtv.cleared(color)                      // a begin-op on the target, inside render_to
ClearDepthStencilView                     -> dsv.cleared(depth, stencil)
D3D12_RENDER_PASS_BEGINNING_ACCESS_PRESERVE -> rtv.preserved()
ID3D12GraphicsCommandList::DiscardResource -> rtv.discarded()
ViewInstanceCount (view instancing)       -> rendering_info view_count               // the pipeline's view_count must match
```

## Presentation (DXGI)

```cpp
IDXGIFactory2::CreateSwapChainForHwnd     -> ctx.create_swapchain({.window = sg::native_window::from_win32(hwnd)})  // -> sg::swapchain_handle; ctx.try_create_swapchain is fallible
DXGI_SWAP_CHAIN_DESC1                     -> sg::swapchain_description               // buffer_count, format, present_mode, enable_hdr
IDXGISwapChain3::GetCurrentBackBufferIndex + GetBuffer -> swapchain.acquire_backbuffer()  // -> sg::render_target_view for this frame
IDXGISwapChain::ResizeBuffers             -> none: acquire_backbuffer resizes to the window
IDXGISwapChain::Present                   -> ctx.submit_command_list_and_present(swapchain, cc::move(cmd))  // folds the present transition in; one per acquire
Present SyncInterval                      -> sg::present_mode                        // vsync or immediate
IDXGISwapChain3::SetColorSpace1 (HDR)     -> swapchain_description enable_hdr
IDXGISwapChain::SetFullscreenState        -> none: no exclusive fullscreen
```

## Ray tracing (DXR)

Structures are built inside a command list, sized from the prebuild query and given transient scratch for you.

```cpp
GetRaytracingAccelerationStructurePrebuildInfo -> none: build_blas and build_tlas size it
BuildRaytracingAccelerationStructure (bottom level) -> cmd.raytracing.build_blas(triangles, flags)  // -> sg::blas_handle
BuildRaytracingAccelerationStructure (top level) -> cmd.raytracing.build_tlas(instances, flags)  // -> sg::tlas_handle; keeps its blases alive
D3D12_RAYTRACING_GEOMETRY_TRIANGLES_DESC  -> sg::blas_triangles                      // build-input buffers need accel_structure_build_input
D3D12_RAYTRACING_GEOMETRY_AABBS_DESC      -> sg::blas_aabbs
D3D12_RAYTRACING_INSTANCE_DESC            -> sg::tlas_instance                       // transform row-major 3x4 like D3D12
D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAGS -> sg::accel_build_flag          // fast_trace by default
PERFORM_UPDATE (bottom level)             -> cmd.raytracing.refit_blas(blas, geometries)  // in place; built with allow_update; rebuild the tlas after
PERFORM_UPDATE (top level)                -> none: build_tlas again, lifetime_scope::transient when it is every frame
CopyRaytracingAccelerationStructure (compaction) -> cmd.raytracing.compact_blas(blas)  // sized by blas->compacted_size_in_bytes(); built with allow_compaction
SRV of a RaytracingAccelerationStructure  -> tlas.as_view()                          // -> sg::tlas_view, bound in a binding group
inline RayQuery                           -> ctx.supports(sg::feature::ray_query)    // same tlas binding, no pipeline needed
ID3D12Device5::CreateStateObject          -> ctx.cached.acquire_raytracing_pipeline(desc)  // ctx.uncached.create_raytracing_pipeline blocks
D3D12_STATE_OBJECT_DESC                   -> sg::raytracing_pipeline_description     // desc.add_raygen_shader / add_hit_shader / add_miss_shader
D3D12_HIT_GROUP_DESC                      -> sg::hit_shader                          // intersection present means a procedural group
D3D12_RAYTRACING_SHADER_CONFIG / PIPELINE_CONFIG -> max_payload_size, max_attribute_size, max_recursion_depth
local root signature                      -> none: everything binds through the global layout
GetShaderIdentifier + a shader-table buffer -> ctx.uncached.create_raytracing_shader_table(tbl)  // tbl is a sg::raytracing_shader_table_description
InstanceContributionToHitGroupIndex       -> table.offset_of(row)                    // rows come from tbl.add_hit_row
SetPipelineState1                         -> cmd.raytracing.bind_pipeline(pipeline)
ID3D12GraphicsCommandList4::DispatchRays  -> cmd.raytracing.dispatch_rays(table, raygen, w, h)
```

## Queries and timestamps

```cpp
ID3D12Device::CreateQueryHeap (TIMESTAMP) -> none: sg leases query heaps
EndQuery (D3D12_QUERY_TYPE_TIMESTAMP)     -> cmd.query.record_gpu_timestamp()        // -> sg::gpu_timestamp; read after submitting
ResolveQueryData                          -> none: resolved and read back at submit
ID3D12CommandQueue::GetTimestampFrequency -> t.try_get_seconds()                     // only differences mean anything
D3D12_QUERY_TYPE_OCCLUSION / PIPELINE_STATISTICS -> none: timestamps are the only query
```

## Deliberately absent

- **Resource barriers and states**: access is inferred per op and per pipeline footprint, and `cmd.ensure_layout` is the one hint you give.
- **Descriptor heaps and handles**: binding groups and staging groups are allocated from heaps sg owns and sizes through `dx12_config`.
- **Command allocators and list reuse**: a list is created per use and recycled by the epoch it belongs to.
- **Fences and events**: epochs are the fence values, and every wait is an awaitable completion rather than a blocking call.
- **Mapped memory, on purpose**: PCIe traffic is one resource the whole machine shares, so every byte crosses it through sg's copy systems, `upload` / `download` / `stream`, which schedule it.
  A persistent mapping is also a lifetime hazard: a pointer the GPU may still read, outliving every check sg makes; an escape hatch may come some day, a mapping API will not.
- **Device addresses**: SGL has no pointers and webgpu no addresses, so a shader reaches memory through a bound view; an escape hatch may come some day.
- **Image blit**: neither portable nor needed; shaped-rendering's routines generate mips and scale on every backend, webgpu included.
- **Explicit queues and async compute**: one direct queue plus a copy queue sg drives through `ctx.upload`, `ctx.download` and `ctx.stream`.
  Async compute is a someday question, `question-sg-async-compute-queue`.
- **Root descriptors and local root signatures**: every resource binds through a binding group of the pipeline layout.
- **Typed buffer views, tiled resources, MSAA resolve and occlusion queries**: not built yet; a texture or structured buffer covers the first, and each of the others has an issue.

# Migrating from Vulkan

What you would write against Vulkan, and what sg has instead — one mapping per line, the Vulkan spelling on the left.
It exists for the search you were about to run: grep for the `vk*` / `Vk*` name you know, and the line it lands on names ours.
The surprise for a Vulkan programmer is how much is gone: barriers, image layouts, memory types, fences, semaphores, pools and render pass objects are sg's job, inferred from what you record.
A line whose right side says `none` names what to do instead, and the closing list collects the larger absences.
The [cheat sheet](../cheat-sheet.md) is the full API; this file only maps.
Back to [docs](_index.md).

## Instance, device and context

`#include <shaped-graphics/backends/vulkan/vulkan_context.hh>` for the factory, `<shaped-graphics/context/context.hh>` for the rest.
One `sg::context` is the instance, the physical device, the device and its queues; everything past creation is backend-neutral.

```cpp
vkCreateInstance  vkCreateDevice            -> sg::create_vulkan_context(config)   // -> cc::result<sg::context_handle>; one call
vkEnumeratePhysicalDevices                  -> sg::enumerate_vulkan_adapters()     // pass the chosen .luid as vulkan_config's adapter_luid
VkPhysicalDeviceProperties                  -> ctx.metrics.adapter()               // sg::adapter_info; driver_version is opaque, compare only
vkGetPhysicalDeviceFeatures2                -> ctx.supports(sg::feature::ray_query)   // coarse; sg enables every feature it reports
VkPhysicalDeviceLimits                      -> ctx.limits()                        // sg::device_limits: portable FLOORS, not the hardware's maximum
VK_EXT_memory_budget                        -> ctx.metrics.query_gpu_memory()      // budget is this process's, not the board size
ppEnabledLayerNames (validation)            -> vulkan_config's enable_validation_layers
ppEnabledExtensionNames                     -> none: sg enables what it uses; vulkan_config's extra_device_extensions for an XR runtime
vkGetDeviceQueue                            -> none: the context owns its queues; transfers run on a copy queue of their own
vkDeviceWaitIdle                            -> co_await ctx.idle_completion()      // no blocking spelling; cc::async_blocking_get where a thread may block
VK_ERROR_DEVICE_LOST                        -> sg::device_lost_exception           // sticky: ctx.is_device_lost(), ctx.take_pending_errors()
vkSetDebugUtilsObjectNameEXT                -> buf.set_debug_name(name)            // textures too; a no-op where the loader lacks VK_EXT_debug_utils
vkCmdBeginDebugUtilsLabelEXT / End          -> auto m = cmd.debug_marker(name)     // the label ends with `m`; regions nest
vkCmdInsertDebugUtilsLabelEXT               -> cmd.insert_debug_marker(name)
vkDestroyDevice  vkDestroyInstance          -> ctx.shutdown()                      // the context must outlive every list and resource it made
```

## Command buffers, submission and frames

A list is single-use: created recording, then submitted or dropped exactly once, in the epoch it was opened in.
An **epoch** is sg's frame and its fence value; `advance_epoch` never waits.

```cpp
vkCreateCommandPool                         -> none: sg recycles a whole epoch's allocators at once
vkAllocateCommandBuffers + vkBeginCommandBuffer -> ctx.create_command_list()      // -> unique_ptr, already recording; infallible
vkEndCommandBuffer                          -> none: submitting ends the recording
vkResetCommandBuffer  vkResetCommandPool    -> none: a list records once; create a new one
VK_COMMAND_BUFFER_LEVEL_SECONDARY           -> none: record several lists on several threads and submit each
vkQueueSubmit  vkQueueSubmit2               -> ctx.submit_command_list(cc::move(cmd))   // -> sg::submission_token
vkFreeCommandBuffers (never submitted)      -> ctx.drop_command_list(cc::move(cmd))   // a list left to die un-consumed warns
VkFence per frame                           -> sg::epoch                           // also the timeline value; ctx.advance_epoch() closes the current one
vkWaitForFences (a frame)                   -> co_await ctx.epoch_completion(e)    // ctx.current_epoch() is the one recording now
vkWaitForFences (one submit)                -> co_await ctx.submission_completion(token)
vkGetFenceStatus                            -> ctx.is_submission_complete(token)   // ctx.completed_epoch() for whole frames
frames-in-flight fence ring                 -> co_await ctx.epochs_in_flight_completion(n)   // or ctx.try_advance_epoch(n), which declines instead
VkSemaphore between queues                  -> none: sg orders lists and copy-queue transfers itself
deletion queue (vkDestroy* after the GPU)   -> none: drop the last handle; ctx.defer_until_retired(fn) for foreign state
```

## Memory and buffers

`#include <shaped-graphics/resource/buffer.hh>`.
Which scope you create on is the lifetime: `ctx.persistent` until the last handle goes, `ctx.transient` until the epoch retires.

```cpp
vkCreateBuffer + vkAllocateMemory + vkBindBufferMemory -> ctx.persistent.create_buffer<T>(count, usage)   // -> sg::buffer<T>
VkBufferCreateInfo (bytes)                  -> ctx.persistent.create_raw_buffer(size, usage)   // -> sg::raw_buffer_handle
VkBufferUsageFlags                          -> sg::buffer_usages                   // a cc::flags set of sg::buffer_usage
VK_BUFFER_USAGE_STORAGE_BUFFER_BIT          -> sg::buffer_usage::readwrite_buffer  // or readonly_buffer: usage names the access
VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT          -> sg::buffer_usage::constants_buffer
VK_BUFFER_USAGE_VERTEX_BUFFER_BIT           -> sg::buffer_usage::vertex_buffer     // and index_buffer, indirect_command_buffer
VK_BUFFER_USAGE_TRANSFER_SRC_BIT / _DST_BIT -> sg::buffer_usage::copy_src  sg::buffer_usage::copy_dst
VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT   -> none: no device addresses; bind a view
VkMemoryPropertyFlags  memoryTypeIndex      -> none: sg picks the memory; the host reaches it through upload and download
staging buffer + vkCmdCopyBuffer at load    -> ctx.persistent.create_buffer_from_data(range, usage)   // filled, no command list
vkMapMemory + memcpy (later update)         -> ctx.upload.bytes_to_buffer(buf, pinned)   // async copy queue; ctx.upload.bytes_to_texture for images
vkCmdUpdateBuffer                           -> cmd.upload.data_to_buffer(buf, span)   // cmd.upload.pod_to_buffer(buf, value) for one T
vkMapMemory on a HOST_CACHED readback       -> cmd.download.data_from_buffer(buf)   // -> sg::data_future<T>; ctx.download is the async twin
vkCmdCopyBuffer                             -> cmd.copy.buffer_bytes_region({.src, .dst, .size_in_bytes})
vkCmdFillBuffer                             -> cmd.copy.fill_buffer({.dst, .value})   // a u32 word; offset and size multiples of 4, no size = to the end
VMA pool / sub-allocating a VkDeviceMemory  -> ctx.persistent.create_memory_heap(size)   // heap->acquire_allocation_for_buffer(size, usage, offset)
vkGetBufferMemoryRequirements               -> heap->memory_requirements_for_buffer(size, usage)   // sg::memory_requirements
per-frame linear allocator                  -> ctx.transient.create_buffer<T>(count, usage)   // expires with its epoch; use past it asserts
vkDestroyBuffer                             -> none: drop the handle; buf->expire() frees it early, once the GPU is done
```

## Images and views

`#include <shaped-graphics/resource/texture.hh>` and `texture_descriptions.hh`.
A view is a value: nothing to create, nothing to destroy.

```cpp
vkCreateImage + memory (2D)                 -> ctx.persistent.create_texture_2d({.format, .width, .height, .usage})   // -> sg::texture_2d
VkImageCreateInfo                           -> sg::texture_description             // ctx.persistent.create_raw_texture(desc), untyped
VkImageType  arrayLayers  CUBE_COMPATIBLE   -> one factory per shape               // ctx.persistent.create_texture_cube(...), create_texture_3d, create_texture_2d_array
VkSampleCountFlagBits                       -> ctx.persistent.create_texture_2d_ms({.sample_count})
VkFormat                                    -> sg::pixel_format                    // a restrictive set every backend has
VkImageUsageFlags                           -> sg::texture_usages                  // a cc::flags set of sg::texture_usage
VK_IMAGE_USAGE_SAMPLED_BIT                  -> sg::texture_usage::texture
VK_IMAGE_USAGE_STORAGE_BIT                  -> sg::texture_usage::image
VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT         -> sg::texture_usage::render_target
VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT -> sg::texture_usage::depth_stencil
vkCreateImageView (sampled)                 -> tex.as_texture_view({.mips = {.start = 1}})   // -> sg::texture_view<VT>
vkCreateImageView (storage)                 -> tex.as_image_view<F>({.mip = 0})    // asserts the texture's format is F
vkCreateImageView (attachment)              -> tex.as_render_target_view()  tex.as_depth_stencil_view()
VkImageSubresourceRange                     -> sg::subresource_range               // sg::subresource_index addresses one
VkImageLayout                               -> none to manage: sg::texture_layout is tracked per subresource   // cmd.ensure_layout(tex, layout) hands one off
vkCmdCopyBufferToImage                      -> cmd.copy.buffer_to_texture({.src, .dst, .src_row_pitch_in_bytes})   // pitch: sg::buffer_texture_row_pitch_alignment
vkCmdCopyImageToBuffer                      -> cmd.copy.texture_to_buffer({.src, .dst, .dst_row_pitch_in_bytes})
vkCmdCopyImage                              -> cmd.copy.texture_to_texture({.src, .dst})   // one format both sides, no depth
vkCmdBlitImage (mip generation)             -> none, on purpose: shaped-rendering's mipmap routines draw it
vkCmdClearColorImage                        -> cmd.copy.clear_texture_float({.texture, .value})   // clear_texture_uint for an integer format; rtv.cleared(color) at a scope's begin
vkCmdResolveImage                           -> none: no MSAA resolve yet
```

## Samplers

`#include <shaped-graphics/binding/sampler.hh>`.

```cpp
vkCreateSampler  VkSamplerCreateInfo        -> sg::sampler                         // a value type; nothing to create or destroy
VkFilter  VkSamplerMipmapMode               -> sg::sampler_filter                  // min_filter, mag_filter, mip_filter
VkSamplerAddressMode                        -> sg::sampler_address_mode            // no border color, no mirror-once
compareEnable + compareOp                   -> sg::compare_op                      // set the sampler's compare
maxAnisotropy                               -> the sampler's max_anisotropy        // picks dx12's mip level on every backend
pImmutableSamplers                          -> sg::named_sampler                   // static: on the group layout
VK_DESCRIPTOR_TYPE_SAMPLER (written later)  -> sg::named_sampler                   // dynamic: on the group
```

## Descriptor sets

`#include <shaped-graphics/binding/binding_group.hh>`.
A descriptor set is a **binding group**, wired **by name** and validated against its layout at creation.
A caller gets `sg::max_binding_groups` (3) of them per pipeline; sg keeps the fourth.

```cpp
VkDescriptorSetLayoutBinding                -> sg::binding                         // reflected from the shader; rarely written by hand
vkCreateDescriptorSetLayout                 -> ctx.cached.acquire_binding_group_layout(bindings)   // or <G>() from a generated group
vkCreatePipelineLayout                      -> ctx.cached.acquire_pipeline_layout({.groups = {gl0, gl1}})
VkPushConstantRange                         -> sg::declared_inline_constants       // an SGL @inline block
vkCmdPushConstants                          -> cmd.compute.set_inline_constants(value)   // and on cmd.raster
VkDescriptorPool + vkAllocateDescriptorSets -> ctx.transient.create_binding_group(layout, views)   // ring-allocated, expires with its epoch
long-lived VkDescriptorSet                  -> ctx.persistent.create_binding_group(layout, views)
VkWriteDescriptorSet                        -> sg::named_view                      // {name, view}, given at creation
vkUpdateDescriptorSets on a live set        -> ctx.persistent.create_staging_binding_group(layout)   // sbg->set_binding(slot, view), then sbg->snapshot()
descriptorCount > 1                         -> sg::bound_view                      // holding one sg::raw_view per element; sg::vacant_view for a hole
VK_EXT_descriptor_indexing (bindless)       -> sg::bindless_array::for_binding(ctx, sbg, name)   // arr.persistent.acquire(view) -> a pinned index
vkCmdBindDescriptorSets                     -> cmd.compute.bind_group(index, group)   // pass.bind_group on a raster scope
VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER           -> buf.as_constants_buffer()           // sg::constants_buffer_view<T>
VK_DESCRIPTOR_TYPE_STORAGE_BUFFER           -> buf.as_readonly_buffer()  buf.as_readwrite_buffer()   // a subrange's offset must be 256-aligned
VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE            -> tex.as_texture_view()
VK_DESCRIPTOR_TYPE_STORAGE_IMAGE            -> tex.as_image_view<F>()              // read, write or read_write is the binding's, never the view's
VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR -> tlas->as_view()                   // sg::tlas_view
VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER     -> none yet: texel buffer views are deferred
```

## Pipelines and shaders

`#include <shaped-graphics/context/cached.hh>`.
`ctx.cached` builds pipelines asynchronously and deduplicates them; `ctx.uncached` is the blocking escape hatch.

```cpp
vkCreateShaderModule                        -> none: a pipeline takes an sg::compiled_shader, which shaped-shader-library produces
VkPipelineShaderStageCreateInfo             -> sg::compiled_shader                 // stage, format, entry point, reflected bindings
vkCreateComputePipelines                    -> ctx.cached.acquire_compute_pipeline({.shader, .layout})   // async; ctx.uncached.create_compute_pipeline blocks
vkCreateGraphicsPipelines                   -> ctx.cached.acquire_raster_pipeline(desc)   // sg::raster_pipeline_description
VkPipelineVertexInputStateCreateInfo        -> sg::vertex_input_layout             // create<V...>() derives it from vertex types
VkPipelineInputAssemblyStateCreateInfo      -> sg::primitive_topology
VkPipelineRasterizationStateCreateInfo      -> sg::rasterization_state             // depth bias is static here
VkPipelineDepthStencilStateCreateInfo       -> sg::depth_stencil_state
VkPipelineColorBlendAttachmentState         -> sg::color_target_state              // presets: sg::blend_alpha, sg::blend_additive
VkPipelineMultisampleStateCreateInfo        -> the description's sample_count
VkPipelineRenderingCreateInfo               -> the description's color_targets and depth_stencil_format   // must match the scope's
VkPipelineDynamicStateCreateInfo            -> none: viewport, scissor, stencil reference and blend constants are always dynamic
VkPipelineCache  vkGetPipelineCacheData     -> pipeline.cached_pipeline_data()     // feed back as desc.cached_pipeline
persistent pipeline cache on disk           -> ctx.cached.cache().set_blob_cache(&c)   // on by default
VK_KHR_pipeline_executable_properties       -> pipeline.driver_statistics()        // with vulkan_config's capture_driver_statistics
```

## Recording work

`#include <shaped-graphics/command_list/command_list.hh>`.
Draws go on the `pass` a rendering scope returns; dispatches on `cmd.compute`.

```cpp
vkCmdBindPipeline (compute)                 -> cmd.compute.bind_pipeline(pipeline)
vkCmdDispatch                               -> cmd.compute.dispatch_groups(x, y, z)   // dispatch_threads rounds up by the workgroup size
vkCmdDispatchIndirect                       -> cmd.compute.dispatch_groups_indirect(args)   // a buffer of sg::dispatch_args
vkCmdBindPipeline (graphics)                -> pass.bind_pipeline(pipeline)        // asserts the scope's formats match the pipeline's
vkCmdBindVertexBuffers                      -> pass.bind_vertex_buffers({vbuf.as_vertex_buffer()})
vkCmdBindIndexBuffer                        -> pass.bind_index_buffer(ibuf.as_index_buffer())   // first index fetch must be 4-byte aligned
vkCmdSetViewport  vkCmdSetScissor           -> pass.set_viewport(vp)  pass.set_scissor(rect)   // unset = the full target
vkCmdSetStencilReference                    -> pass.set_stencil_reference(ref)
vkCmdSetBlendConstants                      -> pass.set_blend_constants(c)
vkCmdDraw                                   -> pass.draw({.vertex_range, .instance_range})   // ranges are {offset, size}
vkCmdDrawIndexed                            -> pass.draw_indexed({.index_range, .instance_range, .vertex_offset})
vkCmdDrawIndirect                           -> none: draw indexed from a repeating index buffer, pass.draw_indexed_indirect
vkCmdDrawIndexedIndirect                    -> pass.draw_indexed_indirect(args, first, count)   // a buffer of sg::draw_indexed_args
vkCmdDrawIndexedIndirectCount               -> pass.draw_indexed_indirect_count(args, count, max_count)   // sg::feature::indirect_draw_count
vkCmdDrawMeshTasksEXT                       -> pass.draw_mesh_tasks(x, y, z)       // polyfilled where the device has no mesh shaders
vkCmdDrawMeshTasksIndirectEXT               -> pass.draw_mesh_tasks_indirect(args)
vkCmdSetDepthBias  vkCmdSetLineWidth        -> none: depth bias is pipeline state, line width is always 1
```

## Barriers and synchronization

sg infers each resource's access from the op that touches it, the bound pipeline's footprint included, and places the barriers.

```cpp
vkCmdPipelineBarrier  vkCmdPipelineBarrier2 -> none: barriers are inferred and placed by sg
VkImageMemoryBarrier (layout transition)    -> none: layouts are tracked; cmd.ensure_layout(tex, layout) for an outside consumer
VkBufferMemoryBarrier                       -> none: inferred from the op
barrier for a bindless array element        -> cmd.compute.declare_array_buffer_access(G::arrays::member, elements)   // and declare_array_texture_access; sg cannot see an index
a barrier inside a render pass              -> cmd.raster.prepare_group(pipeline, index, group)   // before render_to, so the scope is not split
vkCmdSetEvent  vkCmdWaitEvents              -> none
queue family ownership transfer             -> cmd.prepare_for_async(tex, direction)   // only after a list moved a texture an async transfer then touches
raw vkCmd* inside an sg list                -> none on vulkan yet: dx12 and metal have a native scope
```

## Rendering

`#include <shaped-graphics/command_list/raster.hh>`.
Dynamic rendering only, opened as an RAII scope.

```cpp
VkRenderPass  VkFramebuffer                 -> none: targets are named when the scope opens
vkCmdBeginRendering  vkCmdBeginRenderPass   -> cmd.raster.render_to({.color_targets, .depth_stencil_target})   // -> sg::rendering_scope
vkCmdEndRendering  vkCmdEndRenderPass       -> the scope's end   // cmd.raster.manual.end_rendering() pairs a manual begin_rendering
VkRenderingInfo                             -> sg::rendering_info                  // viewport and scissor default to the full target
VkRenderingAttachmentInfo                   -> sg::color_target  sg::depth_stencil_target
VK_ATTACHMENT_LOAD_OP_CLEAR                 -> rtv.cleared(color)                  // dsv.cleared(depth, stencil)
VK_ATTACHMENT_LOAD_OP_LOAD                  -> rtv.preserved()
VK_ATTACHMENT_LOAD_OP_DONT_CARE             -> rtv.discarded()
VK_ATTACHMENT_STORE_OP_*                    -> none: targets are always stored
VkRenderPassMultiviewCreateInfo  viewMask   -> sg::rendering_info view_count       // and the pipeline's; needs sg::feature::view_instancing
subpasses  input attachments                -> none: end the scope and bind the target as a texture
```

## Presentation

`#include <shaped-graphics/present/swapchain.hh>`.

```cpp
VkSurfaceKHR  vkCreateWin32SurfaceKHR       -> sg::native_window                   // sg::native_window::from_win32(hwnd)
vkCreateSwapchainKHR                        -> ctx.create_swapchain({.window = w})   // -> sg::swapchain_handle; ctx.try_create_swapchain
VkSwapchainCreateInfoKHR                    -> sg::swapchain_description           // buffer_count, format, present_mode, enable_hdr
VkPresentModeKHR                            -> sg::present_mode                    // vsync | immediate
vkAcquireNextImageKHR                       -> sc->acquire_backbuffer()            // -> a render_target_view; its size is this frame's
vkQueuePresentKHR                           -> ctx.submit_command_list_and_present(*sc, cc::move(cmd))   // exactly once per acquire
VK_ERROR_OUT_OF_DATE_KHR  swapchain recreation -> none: acquire resizes to the window; sc->set_window_size on wayland
VK_EXT_headless_surface                     -> the description's headless_extent   // ctx.supports_headless_present() asks first
```

## Ray tracing

`#include <shaped-graphics/raytracing/acceleration_structure.hh>`.
Two features: `sg::feature::ray_query` and `sg::feature::raytracing_pipeline`; ask for the one you trace with.

```cpp
vkGetAccelerationStructureBuildSizesKHR     -> none: build_blas and build_tlas size, allocate and scratch themselves
vkCmdBuildAccelerationStructuresKHR (BLAS)  -> cmd.raytracing.build_blas(triangles)   // -> sg::blas_handle
vkCmdBuildAccelerationStructuresKHR (TLAS)  -> cmd.raytracing.build_tlas(instances)   // a tlas keeps its blases alive
VkAccelerationStructureGeometryTrianglesDataKHR -> sg::blas_triangles
VkAccelerationStructureGeometryAabbsDataKHR -> sg::blas_aabbs
VkAccelerationStructureInstanceKHR          -> sg::tlas_instance                   // transform is ROW-major 3x4, unlike tg
VkBuildAccelerationStructureFlagsKHR        -> sg::accel_build_flags
VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR (BLAS) -> cmd.raytracing.refit_blas(blas, geometries)  // in place; built with allow_update
VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR (TLAS) -> none: rebuild; a per-frame tlas can live in the transient scope
vkCmdCopyAccelerationStructureKHR (compact) -> cmd.raytracing.compact_blas(blas)   // sized by blas->compacted_size_in_bytes(); built with allow_compaction
VK_EXT_opacity_micromap                     -> cmd.raytracing.build_micromap(triangles)   // sg::feature::opacity_micromap
vkCreateRayTracingPipelinesKHR              -> ctx.cached.acquire_raytracing_pipeline(desc)   // sg::raytracing_pipeline_description
VkRayTracingShaderGroupCreateInfoKHR        -> sg::hit_shader                      // desc.add_hit_shader(h)
vkGetRayTracingShaderGroupHandlesKHR + SBT  -> ctx.uncached.create_raytracing_shader_table(tbl)   // sg::raytracing_shader_table_description
vkCmdTraceRaysKHR                           -> cmd.raytracing.dispatch_rays(table, raygen, w, h, d)
VK_KHR_ray_query                            -> sg::feature::ray_query              // bind tlas->as_view(); emulated on webgpu
```

## Timestamps

`#include <shaped-graphics/query/gpu_timestamp.hh>`.

```cpp
vkCreateQueryPool (TIMESTAMP)               -> none: sg leases query heaps itself
vkCmdWriteTimestamp                         -> cmd.query.record_gpu_timestamp()    // -> sg::gpu_timestamp; read after submitting
vkGetQueryPoolResults                       -> t.try_get_ticks()                   // polls; co_await t.ticks() waits
timestampPeriod                             -> t.try_get_seconds()                 // only differences mean anything
VK_QUERY_TYPE_OCCLUSION  PIPELINE_STATISTICS -> none
```

## Deliberately absent

- **Barriers and image layouts**: sg infers access from each op and the bound pipeline's footprint; only bindless array elements are declared.
- **Memory types**: create through a scope; sg picks the heap.
- **Mapped memory, on purpose**: PCIe traffic is one resource the whole machine shares, so every byte crosses it through sg's copy systems, `upload` / `download` / `stream`, which schedule it.
  A persistent mapping is also a lifetime hazard: a pointer the GPU may still read, outliving every check sg makes; an escape hatch may come some day, a mapping API will not.
- **Device addresses**: SGL has no pointers and webgpu no addresses, so a shader reaches memory through a bound view; an escape hatch may come some day.
- **Image blit**: neither portable nor needed; shaped-rendering's routines generate mips and scale on every backend, webgpu included.
- **Fences, semaphores and events**: epochs and submission tokens answer "is it done?", always as an awaitable, never a blocking wait.
- **Command pools, secondary buffers and resets**: a list records once and is consumed; parallel recording is several lists.
- **Queue selection**: one context owns its queues, and async transfers take the copy queue on their own.
- **Descriptor pools and in-place updates**: a binding group is immutable, and a staging binding group snapshots a mutable table into one.
- **Render pass and framebuffer objects, subpasses**: a rendering scope names its targets and how each begins.
- **Store ops**: not built yet (`feat-sg-store-ops`); every target is stored at the end of a pass.
- **Shader modules and specialization constants**: shaped-shader-library compiles a package into the `compiled_shader` a pipeline takes.
- **Non-indexed indirect draws**: `draw_indexed_indirect` over a repeating index buffer replaces them, and shades shared vertices once.
- **Swapchain recreation**: `acquire_backbuffer` follows the window's size by itself.

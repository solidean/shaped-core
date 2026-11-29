// vulkan_command_list raster recording.
// The rendering scope transitions its targets, resolves their image views and opens a dynamic-rendering instance;
// the bind path and draws follow the compute ones, keyed to the graphics stages.
//
// Two things differ from dx12 structurally.
// There is no render-pass or framebuffer object to build and no RTV/DSV heap to allocate from, because dynamic
// rendering takes image views directly — so `sg::rendering_info` maps almost field for field onto
// VkRenderingAttachmentInfo, clear values and all.
// And a target's begin-op is the attachment's loadOp rather than a separate clear command, which is what lets a tiler
// avoid loading contents it is about to overwrite.

#include <clean-core/common/assert.hh>
#include <clean-core/common/assertf.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/fixed_vector.hh>
#include <shaped-graphics/backends/vulkan/vulkan_binding_group.hh>
#include <shaped-graphics/backends/vulkan/vulkan_buffer.hh>
#include <shaped-graphics/backends/vulkan/vulkan_command_list.hh>
#include <shaped-graphics/backends/vulkan/vulkan_compute_pipeline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/backends/vulkan/vulkan_format.hh>
#include <shaped-graphics/backends/vulkan/vulkan_raster_pipeline.hh>
#include <shaped-graphics/backends/vulkan/vulkan_texture.hh>
#include <shaped-graphics/barrier/access_inference.hh>
#include <shaped-graphics/command_list/raster.hh>
#include <shaped-graphics/context/impl/debug_windows.hh>
#include <shaped-graphics/resource/pixel_format.hh>

namespace sg::backend::vulkan
{
namespace
{
[[nodiscard]] vulkan_texture const& as_vulkan_texture(sg::raw_texture_handle const& tex)
{
    // Only vulkan textures ever reach a vulkan command list, so static_cast is sound.
    // The dynamic_cast is the debug-only check, stripped in release where CC_ASSERT leaves its condition unevaluated.
    CC_ASSERT(std::dynamic_pointer_cast<vulkan_texture const>(tex) != nullptr, "target texture is not a vulkan "
                                                                               "texture");
    return static_cast<vulkan_texture const&>(*tex);
}

[[nodiscard]] vulkan_buffer const& as_vulkan_buffer(sg::raw_buffer_handle const& buf)
{
    CC_ASSERT(std::dynamic_pointer_cast<vulkan_buffer const>(buf) != nullptr, "buffer is not a vulkan buffer");
    return static_cast<vulkan_buffer const&>(*buf);
}

/// The attachment load operation a target's begin-op asks for.
/// `discard` is DONT_CARE, so the contents become undefined rather than being loaded.
[[nodiscard]] VkAttachmentLoadOp to_vk_load_op(sg::target_op op)
{
    switch (op)
    {
    case sg::target_op::preserve:
        return VK_ATTACHMENT_LOAD_OP_LOAD;
    case sg::target_op::clear:
        return VK_ATTACHMENT_LOAD_OP_CLEAR;
    case sg::target_op::discard:
        return VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    }
    CC_UNREACHABLE("unhandled target_op");
}
} // namespace

void vulkan_command_list::raster_begin_rendering(sg::rendering_info const& info)
{
    CC_ASSERT(!_in_render_pass, "begin_rendering called while a rendering scope is already open");
    CC_ASSERT(!info.color_targets.empty() || info.depth_stencil_target.has_value(),
              "a rendering scope needs at least one color or depth-stencil target");

    // 1) Transition each target to its output layout and flush before the instance opens.
    //    A layout transition inside a dynamic-rendering instance is not allowed, so this cannot be deferred the way a
    //    dispatch's barriers are.
    for (auto const& ct : info.color_targets)
        (void)track_texture_access(as_vulkan_texture(ct.view.texture()), ct.view.range(),
                                   sg::pipeline_stage_flag::render_target, sg::access_flag::color_write,
                                   sg::texture_layout::render_target);
    if (info.depth_stencil_target.has_value())
    {
        auto const& dt = info.depth_stencil_target.value();
        (void)track_texture_access(as_vulkan_texture(dt.view.texture()), dt.view.range(),
                                   sg::pipeline_stage_flag::depth_stencil_target, sg::access_flag::depth_write,
                                   sg::texture_layout::depth_readwrite);
    }
    flush_barriers();

    // 2) One attachment per target, each naming the image view its texture holds for this epoch.
    //    Kept on the list, because a mid-pass barrier has to close and reopen the instance from them.
    auto const attachment_view = [&](auto const& view)
    {
        return acquire_attachment_view(_ctx, as_vulkan_texture(view.texture()), created_in_epoch(), view.dimension(),
                                       view.format(), view.range(), _created_attachment_views);
    };
    auto& color_attachments = _rendering_color_attachments;
    color_attachments.clear();
    for (auto const& ct : info.color_targets)
    {
        auto attachment = VkRenderingAttachmentInfo{
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = attachment_view(ct.view),
            .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            .loadOp = to_vk_load_op(ct.op),
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };
        if (ct.op == sg::target_op::clear)
            attachment.clearValue.color
                = {.float32 = {ct.clear_color[0], ct.clear_color[1], ct.clear_color[2], ct.clear_color[3]}};
        color_attachments.push_back(attachment);
    }

    auto& depth_attachment = _rendering_depth_attachment;
    auto& stencil_attachment = _rendering_stencil_attachment;
    depth_attachment = {};
    stencil_attachment = {};
    _rendering_has_depth = info.depth_stencil_target.has_value();
    _rendering_has_stencil = false;
    if (info.depth_stencil_target.has_value())
    {
        auto const& dt = info.depth_stencil_target.value();
        depth_attachment = VkRenderingAttachmentInfo{
            .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            .imageView = attachment_view(dt.view),
            .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            .loadOp = to_vk_load_op(dt.op),
            .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        };
        depth_attachment.clearValue.depthStencil = {.depth = dt.clear_depth, .stencil = u32(dt.clear_stencil)};

        // Vulkan takes the two aspects as separate attachments, where sg (like D3D12) has one depth-stencil target.
        // They name the same view and the same op — the split is the API's, not the caller's.
        _rendering_has_stencil = sg::has_stencil(dt.view.format());
        stencil_attachment = depth_attachment;
    }

    // 3) The render area, and the viewport / scissor defaults, both from the target extent.
    int extent_w = 1;
    int extent_h = 1;
    // a view over several layers of an array is a layered target, whose layer a vertex stage picks
    auto layers = cc::start_end{.start = 0, .end = 1};
    if (!info.color_targets.empty())
    {
        extent_w = info.color_targets[0].view.width();
        extent_h = info.color_targets[0].view.height();
        layers = info.color_targets[0].view.range().array_range;
    }
    else
    {
        extent_w = info.depth_stencil_target.value().view.width();
        extent_h = info.depth_stencil_target.value().view.height();
        layers = info.depth_stencil_target.value().view.range().array_range;
    }
    _rendering_layer_count = u32(layers.end - layers.start);
    // Several views replace the layer count: view `i` renders into layer `i` of every attachment.
    _rendering_view_mask = info.view_count > 1 ? (1u << u32(info.view_count)) - 1u : 0u;

    _rendering_area = {.offset = {0, 0}, .extent = {u32(extent_w), u32(extent_h)}};

    auto const rendering = VkRenderingInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = _rendering_area,
        .layerCount = _rendering_layer_count,
        .viewMask = _rendering_view_mask,
        .colorAttachmentCount = u32(color_attachments.size()),
        .pColorAttachments = color_attachments.empty() ? nullptr : color_attachments.data(),
        .pDepthAttachment = _rendering_has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = _rendering_has_stencil ? &stencil_attachment : nullptr,
    };
    vkCmdBeginRendering(_buffer, &rendering);
    _in_render_pass = true;

    // 4) Viewport + scissor default to the full target extent, the common "render to the whole target" case.
    if (info.viewport.has_value())
        raster_set_viewport(info.viewport.value());
    else
        raster_set_viewport({.offset = tg::pos2f(0.0f, 0.0f), .size = tg::vec2f(float(extent_w), float(extent_h))});

    if (info.scissor.has_value())
        raster_set_scissor(info.scissor.value());
    else
        raster_set_scissor(tg::aabb2i(tg::pos2i(0, 0), tg::pos2i(extent_w, extent_h)));

    // The blend constants are 0 until set, per rendering scope, which Vulkan leaves undefined for dynamic state.
    raster_set_blend_constants(tg::vec4f(0, 0, 0, 0));
}

void vulkan_command_list::reopen_rendering()
{
    // Every load op becomes LOAD: the contents are real by now, and a CLEAR here would erase what the pass has
    // already drawn.
    // Bound pipeline, descriptors, vertex buffers and dynamic state are command-buffer scoped rather than instance
    // scoped, so none of them has to be replayed.
    for (auto& a : _rendering_color_attachments)
        a.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    _rendering_depth_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    _rendering_stencil_attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;

    auto const rendering = VkRenderingInfo{
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = _rendering_area,
        .layerCount = _rendering_layer_count,
        .viewMask = _rendering_view_mask,
        .colorAttachmentCount = u32(_rendering_color_attachments.size()),
        .pColorAttachments = _rendering_color_attachments.empty() ? nullptr : _rendering_color_attachments.data(),
        .pDepthAttachment = _rendering_has_depth ? &_rendering_depth_attachment : nullptr,
        .pStencilAttachment = _rendering_has_stencil ? &_rendering_stencil_attachment : nullptr,
    };
    vkCmdBeginRendering(_buffer, &rendering);
}

void vulkan_command_list::suspend_rendering(cc::string_view cause, split_remedy remedy)
{
    if (!_in_render_pass || _rendering_suspended)
        return;

    vkCmdEndRendering(_buffer);
    _rendering_split_cause = cause;
    _rendering_split_remedy = remedy;
    _rendering_suspended = true;
}

void vulkan_command_list::resume_rendering()
{
    if (!_rendering_suspended)
        return;

    // The split is counted here rather than at the suspend: a scope whose last draw is behind it reopens nothing.
    note_render_pass_split(_rendering_split_cause, _rendering_split_remedy);
    _rendering_suspended = false;
    reopen_rendering();
}

void vulkan_command_list::raster_end_rendering()
{
    CC_ASSERT(_in_render_pass, "end_rendering called with no open rendering scope");
    // A suspended instance was ended already, and nothing reopened it since.
    if (!_rendering_suspended)
        vkCmdEndRendering(_buffer);
    _rendering_suspended = false;
    _in_render_pass = false;
    _rendering_color_attachments.clear();
    _rendering_has_depth = false;
    _rendering_has_stencil = false;

    // The graphics bind + IA state is scoped to the pass it was set up in.
    _bound_raster_layout = nullptr;
    _bound_raster_groups.clear();
    _bound_raster_footprint = nullptr;
    _bound_raster_footprint_owner = nullptr;
    _bound_vertex_buffers.clear();
    _bound_index_buffer = nullptr;

    // The core ended the values' half already; this is the list's.
    _raster_arrays.end_all();
}

// --- draw recording (reached through cmd.raster / cmd.raster.manual) -----------------------------------

void vulkan_command_list::raster_bind_pipeline(sg::raster_pipeline const& pipeline)
{
    keep_bound(pipeline.weak_from_this().lock());
    CC_ASSERT(_in_render_pass, "bind_pipeline requires an open rendering scope");
    auto const* rp = dynamic_cast<vulkan_raster_pipeline const*>(&pipeline);
    CC_ASSERT(rp != nullptr, "raster_pipeline is not a vulkan raster_pipeline");

    auto const binding = VkDescriptorBufferBindingInfoEXT{
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_BUFFER_BINDING_INFO_EXT,
        .address = _ctx._descriptor_heap.device_address(),
        .usage = VK_BUFFER_USAGE_RESOURCE_DESCRIPTOR_BUFFER_BIT_EXT | VK_BUFFER_USAGE_SAMPLER_DESCRIPTOR_BUFFER_BIT_EXT,
    };
    _ctx._descriptor_functions.cmd_bind_descriptor_buffers(_buffer, 1, &binding);
    vkCmdBindPipeline(_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS, rp->_pipeline);

    // The topology is baked into the pipeline, so unlike dx12 there is no separate IA topology call.
    _bound_raster_layout = rp->layout.get();
    _bound_raster_layout->bind_reserved(_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                        bind_debug_window(pipeline.footprint()));
    _bound_raster_groups.clear_resize_to_filled(_bound_raster_layout->_groups.size(), nullptr);
    _bound_raster_footprint = &pipeline.footprint();
    _bound_raster_footprint_owner = &pipeline;
}

void vulkan_command_list::raster_bind_group(int group_index, sg::binding_group const& group)
{
    keep_bound(group.weak_from_this().lock());
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before binding groups");
    CC_ASSERT(group_index >= 0 && group_index < int(_bound_raster_groups.size()), "binding-group slot out of range "
                                                                                  "for the bound pipeline layout");

    auto const* vg = dynamic_cast<vulkan_binding_group const*>(&group);
    CC_ASSERT(vg != nullptr, "binding_group is not a vulkan binding_group");
    CC_ASSERT(!(vg->transient && vg->creation_epoch != _ctx.current_epoch()),
              "transient binding_group used past its epoch (its descriptors have been recycled)");
    CC_ASSERTF(vg->layout == _bound_raster_layout->_groups[group_index], "{}",
               sg::impl::describe_layout_mismatch(group_index, _bound_raster_layout->_groups[group_index].get(),
                                                  vg->layout.get()));
    auto const pinned = vg->layout->group_index();
    CC_ASSERTF(!pinned.has_value() || pinned.value() == u32(group_index),
               "binding_group is pinned to group index {} by its bindings and cannot be bound at slot {}",
               pinned.value_or(0), group_index);

    _bound_raster_groups[group_index] = vg;

    u32 const buffer_index = 0;
    auto const offset = VkDeviceSize(vg->range.offset);
    _ctx._descriptor_functions.cmd_set_descriptor_offsets(_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                                                          _bound_raster_layout->_layout, u32(group_index), 1,
                                                          &buffer_index, &offset);
}

void vulkan_command_list::raster_bind_vertex_buffers(int first_slot, cc::span<sg::vertex_buffer_view const> views)
{
    CC_ASSERT(first_slot >= 0, "vertex buffer slot must be non-negative");
    if (views.empty())
        return;

    cc::fixed_vector<VkBuffer, sg::max_vertex_buffers> buffers;
    cc::fixed_vector<VkDeviceSize, sg::max_vertex_buffers> offsets;
    for (int i = 0; i < int(views.size()); ++i)
    {
        auto const& v = views[i];
        CC_ASSERT(v.buffer != nullptr, "vertex_buffer_view has no buffer");
        auto const& buf = as_vulkan_buffer(v.buffer);
        buffers.push_back(buf._buffer);
        offsets.push_back(VkDeviceSize(v.offset_in_bytes));

        // Remember the buffer at its slot so its vertex_read is declared for barriers at draw time.
        // The stride is the pipeline's vertex-input state here, not a bind parameter as it is in D3D12.
        int const slot = first_slot + i;
        while (int(_bound_vertex_buffers.size()) <= slot)
            _bound_vertex_buffers.push_back(nullptr);
        _bound_vertex_buffers[slot] = &buf;
    }

    vkCmdBindVertexBuffers(_buffer, u32(first_slot), u32(buffers.size()), buffers.data(), offsets.data());
}

void vulkan_command_list::raster_bind_index_buffer(sg::index_buffer_view const& view)
{
    CC_ASSERT(view.buffer != nullptr, "index_buffer_view has no buffer");
    CC_ASSERT(view.offset_in_bytes % sg::index_buffer_offset_alignment == 0,
              "an index_buffer_view's offset must be 4-byte aligned — see sg::index_buffer_offset_alignment");
    auto const& buf = as_vulkan_buffer(view.buffer);
    vkCmdBindIndexBuffer(_buffer, buf._buffer, VkDeviceSize(view.offset_in_bytes),
                         view.format == sg::index_format::uint16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    _bound_index_buffer = &buf;
    _index_format = view.format;
    _index_view_offset_in_bytes = view.offset_in_bytes;
}

u32 vulkan_command_list::raster_declare_array_buffer_access(cc::string_view binding_name,
                                                            cc::span<sg::array_buffer_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_buffer_access requires a binding name");
    auto const id = next_array_declaration_id();
    _raster_arrays.declare_buffers(id, binding_name, elements);
    return id;
}

u32 vulkan_command_list::raster_declare_array_texture_access(cc::string_view binding_name,
                                                             cc::span<sg::array_texture_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_texture_access requires a binding name");
    auto const id = next_array_declaration_id();
    _raster_arrays.declare_textures(id, binding_name, elements);
    return id;
}

namespace
{
/// Negative height flips the Y axis, which is what makes a shader written for D3D12's top-left origin render the same
/// way here — the one place sg's viewport does not translate field for field.
VkViewport vulkan_viewport(sg::viewport const& vp)
{
    return VkViewport{
        .x = vp.offset[0],
        .y = vp.offset[1] + vp.size[1],
        .width = vp.size[0],
        .height = -vp.size[1],
        .minDepth = vp.min_depth,
        .maxDepth = vp.max_depth,
    };
}

/// Vulkan's validation refuses a negative offset, though it clips an extent past the target, and sg allows both.
VkRect2D vulkan_scissor(tg::aabb2i const& rect)
{
    auto const x0 = cc::max(rect.min[0], 0);
    auto const y0 = cc::max(rect.min[1], 0);
    auto const x1 = cc::max(rect.max[0], x0);
    auto const y1 = cc::max(rect.max[1], y0);
    return VkRect2D{
        .offset = {x0, y0},
        .extent = {u32(x1 - x0), u32(y1 - y0)},
    };
}
} // namespace

// The counts are dynamic too (VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT), so one pipeline draws into one viewport or many.
void vulkan_command_list::raster_set_viewport(sg::viewport const& vp)
{
    auto const v = vulkan_viewport(vp);
    vkCmdSetViewportWithCount(_buffer, 1, &v);
}

void vulkan_command_list::raster_set_scissor(tg::aabb2i const& rect)
{
    auto const r = vulkan_scissor(rect);
    vkCmdSetScissorWithCount(_buffer, 1, &r);
}

void vulkan_command_list::raster_set_viewports(cc::span<sg::viewport const> viewports)
{
    CC_ASSERT(!viewports.empty() && viewports.size() <= sg::max_viewports, "set_viewports takes 1 to max_viewports "
                                                                           "viewports");
    VkViewport v[sg::max_viewports] = {};
    VkRect2D r[sg::max_viewports] = {};
    for (auto i = isize(0); i < viewports.size(); ++i)
    {
        v[i] = vulkan_viewport(viewports[i]);
        auto const& vp = viewports[i];
        r[i] = vulkan_scissor(tg::aabb2i(tg::pos2i(int(vp.offset[0]), int(vp.offset[1])),
                                         tg::pos2i(int(vp.offset[0] + vp.size[0]), int(vp.offset[1] + vp.size[1]))));
    }
    // the scissor count must match the viewport count, so each viewport takes its own rect as dx12 does
    vkCmdSetViewportWithCount(_buffer, u32(viewports.size()), v);
    vkCmdSetScissorWithCount(_buffer, u32(viewports.size()), r);
}

void vulkan_command_list::raster_set_scissors(cc::span<tg::aabb2i const> rects)
{
    CC_ASSERT(!rects.empty() && rects.size() <= sg::max_viewports, "set_scissors takes 1 to max_viewports rects");
    VkRect2D r[sg::max_viewports] = {};
    for (auto i = isize(0); i < rects.size(); ++i)
        r[i] = vulkan_scissor(rects[i]);
    vkCmdSetScissorWithCount(_buffer, u32(rects.size()), r);
}

void vulkan_command_list::raster_set_stencil_reference(u32 reference)
{
    vkCmdSetStencilReference(_buffer, VK_STENCIL_FACE_FRONT_AND_BACK, reference);
}

void vulkan_command_list::raster_set_blend_constants(tg::vec4f constants)
{
    vkCmdSetBlendConstants(_buffer, constants.data);
}

void vulkan_command_list::raster_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset)
{
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before setting inline constants");
    CC_ASSERT(_bound_raster_layout->_inline_constants_bytes > 0, "the bound pipeline layout declares no "
                                                                 "inline_constants block");
    CC_ASSERT(data.size() % 4 == 0, "inline-constants payload size must be a multiple of 4 bytes");

    isize const off = offset.value_or(0);
    CC_ASSERT(off >= 0 && off % 4 == 0, "inline-constants offset must be non-negative and a multiple of 4");
    if (offset.has_value())
        CC_ASSERT(off + data.size() <= isize(_bound_raster_layout->_inline_constants_bytes),
                  "partial inline-constants update exceeds the declared block size");
    else
        CC_ASSERT(data.size() == isize(_bound_raster_layout->_inline_constants_bytes),
                  "full inline-constants replace must match the declared block size");

    vkCmdPushConstants(_buffer, _bound_raster_layout->_layout, VK_SHADER_STAGE_ALL, u32(off), u32(data.size()),
                       data.data());
}

void vulkan_command_list::declare_raster_draw_barriers(bool indexed)
{
    // Bound groups' shader reads/writes, same policy as compute_dispatch, keyed to the graphics stages.
    // Array bindings are tracked as the caller declared them, at the stages the code touches each in.
    auto const graphics_stages = sg::pipeline_stage_flag::vertex | sg::pipeline_stage_flag::fragment;
    bind_software_trace(*_bound_raster_layout, _bound_raster_groups, VK_PIPELINE_BIND_POINT_GRAPHICS);
    declare_group_accesses(_bound_raster_groups, _bound_raster_footprint, graphics_stages);
    declare_array_accesses(_bound_raster_groups, _bound_raster_footprint, _bound_raster_footprint_owner,
                           graphics_stages, _raster_arrays);

    // The input assembler reads the bound vertex buffers; an indexed draw also fetches the index buffer.
    for (auto const* vb : _bound_vertex_buffers)
        if (vb != nullptr)
            track_buffer_access(*vb, sg::pipeline_stage_flag::vertex, sg::access_flag::vertex_read);
    if (indexed && _bound_index_buffer != nullptr)
        track_buffer_access(*_bound_index_buffer, sg::pipeline_stage_flag::vertex, sg::access_flag::index_read);
}

void vulkan_command_list::raster_prepare_group(sg::raster_pipeline const& pipeline,
                                               int group_index,
                                               sg::binding_group const& group)
{
    CC_ASSERT(!_in_render_pass, "a scope is prepared before it opens");
    auto const* rp = dynamic_cast<vulkan_raster_pipeline const*>(&pipeline);
    auto const* vg = dynamic_cast<vulkan_binding_group const*>(&group);
    CC_ASSERT(rp != nullptr && vg != nullptr, "the prepared pipeline or group is not vulkan's");
    CC_ASSERT(group_index >= 0 && group_index < int(rp->layout->_groups.size()), "binding-group slot out of range "
                                                                                 "for the pipeline's layout");
    CC_ASSERTF(vg->layout == rp->layout->_groups[group_index], "{}",
               sg::impl::describe_layout_mismatch(group_index, rp->layout->_groups[group_index].get(), vg->layout.get()));
    CC_ASSERT(!(vg->transient && vg->creation_epoch != _ctx.current_epoch()),
              "transient binding_group used past its epoch (its descriptors have been recycled)");

    // What it tracks is held by raw pointer until the flush, which the group outlives once the list keeps it.
    keep_bound(group.weak_from_this().lock());
    auto const graphics_stages = sg::pipeline_stage_flag::vertex | sg::pipeline_stage_flag::fragment;
    auto const& footprint = pipeline.footprint();
    declare_group_views(group_index, *vg, &footprint, graphics_stages);

    // The draw declares the pipeline's debug window too, which a reset copy may have written just before.
    if (sg::impl::debug_windows::k_enabled)
    {
        auto const window = _ctx.debug_windows().window_for_recording(!footprint.debug_stages().is_empty());
        auto const stages = footprint.debug_stages().is_empty() ? graphics_stages : footprint.debug_stages();
        (void)track_buffer_access(static_cast<vulkan_buffer const&>(*window), stages, sg::access_flag::shader_append);
    }

    // Arrays declared on cmd.raster before the scope apply to this group as a draw applies them, and the draw finds them current.
    // An application's skip guard holds only until the next flush, so this one flushes here rather than with the targets.
    if (!vg->array_bindings.empty())
    {
        auto groups = cc::vector<vulkan_binding_group const*>::create_filled(group_index + 1, nullptr);
        groups[group_index] = vg;
        declare_array_accesses(groups, &footprint, &pipeline, graphics_stages, _raster_arrays);
        flush_barriers();
    }
}

void vulkan_command_list::raster_prepare_buffer(sg::raw_buffer_handle const& buffer,
                                                sg::pipeline_stage_flags stages,
                                                sg::access_flags access)
{
    CC_ASSERT(!_in_render_pass, "a scope is prepared before it opens");
    auto const vk_buffer = std::dynamic_pointer_cast<vulkan_buffer const>(buffer);
    CC_ASSERT(vk_buffer != nullptr, "the prepared buffer is not a vulkan buffer");
    CC_ASSERT(!vk_buffer->is_expired(), "a prepared buffer is a transient buffer used past its epoch");
    keep_bound(vk_buffer);
    track_buffer_access(*vk_buffer, stages, access);
}

void vulkan_command_list::raster_draw(sg::draw_config const& config)
{
    CC_ASSERT(_in_render_pass, "draw requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    CC_ASSERT(config.vertex_range.offset >= 0 && config.vertex_range.size >= 0, "vertex range must be non-negative");
    CC_ASSERT(config.instance_range.offset >= 0 && config.instance_range.size >= 0, "instance range must be "
                                                                                    "non-negative");

    declare_raster_draw_barriers(false);
    flush_barriers();
    resume_rendering();
    vkCmdDraw(_buffer, u32(config.vertex_range.size), u32(config.instance_range.size), u32(config.vertex_range.offset),
              u32(config.instance_range.offset));
}

void vulkan_command_list::raster_draw_mesh_tasks(int x, int y, int z)
{
    CC_ASSERT(_in_render_pass, "draw_mesh_tasks requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    CC_ASSERT(_ctx._cmd_draw_mesh_tasks != nullptr, "a mesh draw needs VK_EXT_mesh_shader");
    declare_raster_draw_barriers(false);
    flush_barriers();
    resume_rendering();
    _ctx._cmd_draw_mesh_tasks(_buffer, u32(x), u32(y), u32(z));
}

void vulkan_command_list::raster_draw_mesh_polyfilled(sg::impl::mesh_polyfill_state const& polyfill, int x, int y, int z)
{
    draw_mesh_polyfilled(polyfill, {x, y, z}, nullptr, 0);
}

void vulkan_command_list::raster_draw_mesh_polyfilled_indirect(sg::impl::mesh_polyfill_state const& polyfill,
                                                               sg::raw_buffer_handle const& args,
                                                               isize offset_in_bytes,
                                                               isize count)
{
    auto const buffer = std::dynamic_pointer_cast<vulkan_buffer const>(args);
    CC_ASSERT(buffer != nullptr, "indirect mesh draw arguments are not a vulkan buffer");
    CC_ASSERT(!buffer->is_expired(), "indirect mesh draw arguments are a transient buffer used past its epoch");
    keep_bound(buffer);
    for (auto i = isize(0); i < count; ++i)
        draw_mesh_polyfilled(polyfill, {0, 0, 0}, buffer, offset_in_bytes + i * isize(sizeof(sg::dispatch_args)));
}

void vulkan_command_list::draw_mesh_polyfilled(sg::impl::mesh_polyfill_state const& polyfill,
                                               cc::fixed_array<int, 3> grid,
                                               std::shared_ptr<vulkan_buffer const> const& args,
                                               isize offset_in_bytes)
{
    CC_ASSERT(_in_render_pass, "draw_mesh_tasks requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    keep_bound(polyfill.compute);
    keep_bound(polyfill.task);
    keep_bound(polyfill.launched);
    keep_bound(polyfill.scan);

    // Buffers of the draw's own, so no draw's compute forms wait on an earlier one's reads; records launch the mesh
    // workgroups behind a task stage and on an indirect draw, whose counts the GPU then writes into them.
    auto const by_records = polyfill.task != nullptr || args != nullptr;
    auto const groups = i64(grid[0]) * i64(grid[1]) * i64(grid[2]);
    auto const slots = !by_records     ? groups
                     : args != nullptr ? i64(polyfill.indirect_capacity())
                                       : i64(polyfill.task_capacity(isize(groups)));
    auto const held = polyfill.task == nullptr ? i64(1) : args != nullptr ? i64(polyfill.indirect_capacity()) : groups;
    auto const scratch_raw = _ctx.transient.create_raw_buffer(isize(slots * polyfill.words_per_group * 4),
                                                              sg::buffer_usage::readwrite_buffer);
    auto const scratch = std::dynamic_pointer_cast<vulkan_buffer const>(scratch_raw);
    CC_ASSERT(scratch != nullptr, "the mesh polyfill's slot buffer is not a vulkan buffer");
    keep_bound(scratch);
    _mesh_slots = scratch->_device_address;
    _mesh_slots_bytes = scratch->size_in_bytes();
    auto records = std::shared_ptr<vulkan_buffer const>();
    if (by_records)
    {
        records = std::dynamic_pointer_cast<vulkan_buffer const>(_ctx.transient.create_raw_buffer(
            isize((12 + held * polyfill.record_words) * 4),
            sg::buffer_usage::readwrite_buffer | sg::buffer_usage::indirect_command_buffer | sg::buffer_usage::copy_dst));
        CC_ASSERT(records != nullptr, "the mesh polyfill's record buffer is not a vulkan buffer");
        keep_bound(records);
        _task_slots = records->_device_address;
        _task_slots_bytes = records->size_in_bytes();
    }

    // Each compute form, outside the rendering instance, over the groups bound for the draw; push constants are no
    // bind point's, so the draw's own reach it.
    suspend_rendering("a polyfilled mesh draw", split_remedy::none);
    if (by_records)
    {
        // the header's task grid, and an indirect draw's one record with no task stage, before any form reads them
        auto const upload = [&](cc::span<u32 const> words, isize word)
        { upload_bytes_to_buffer(records, cc::as_bytes(words), word * 4); };
        auto const copy_args = [&](isize word)
        {
            track_buffer_access(*args, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
            track_buffer_access(*records, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
            flush_barriers();
            auto const region = VkBufferCopy{
                .srcOffset = VkDeviceSize(offset_in_bytes),
                .dstOffset = VkDeviceSize(word * 4),
                .size = VkDeviceSize(sizeof(sg::dispatch_args)),
            };
            vkCmdCopyBuffer(_buffer, args->_buffer, records->_buffer, 1, &region);
        };
        if (args == nullptr)
        {
            u32 const task_grid[] = {u32(grid[0]), u32(grid[1]), u32(grid[2])};
            upload(task_grid, 9);
        }
        else if (polyfill.task != nullptr)
            copy_args(9);
        else
        {
            u32 const one[] = {1, 1, 1};
            upload(one, 9);
            copy_args(12);
        }
    }
    auto const raster_window = _bound_debug_window;
    u32 const buffer_index = 0;
    auto const bind_half = [&](sg::compute_pipeline const& pipeline, cc::fixed_array<int, 3> grid_threads)
    {
        auto const* const half = dynamic_cast<vulkan_compute_pipeline const*>(&pipeline);
        CC_ASSERT(half != nullptr, "a polyfill's compute form is not a vulkan compute_pipeline");
        auto const& layout = *half->layout;
        vkCmdBindPipeline(_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, half->_pipeline);
        (void)bind_debug_window(half->footprint());
        for (isize g = 0; g < _bound_raster_groups.size() && g < layout._groups.size(); ++g)
            if (auto const* const group = _bound_raster_groups[g]; group != nullptr)
            {
                auto const offset = VkDeviceSize(group->range.offset);
                _ctx._descriptor_functions.cmd_set_descriptor_offsets(
                    _buffer, VK_PIPELINE_BIND_POINT_COMPUTE, layout._layout, u32(g), 1, &buffer_index, &offset);
            }
        _dispatch_grid[0] = grid_threads[0];
        _dispatch_grid[1] = grid_threads[1];
        _dispatch_grid[2] = grid_threads[2];
        bind_software_trace(layout, _bound_raster_groups, VK_PIPELINE_BIND_POINT_COMPUTE);
        declare_group_accesses(_bound_raster_groups, &half->footprint(), sg::pipeline_stage_flag::compute);
        if (layout._holds_mesh_slots)
            track_buffer_access(*scratch, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
        if (layout._holds_task_slots)
            track_buffer_access(*records, sg::pipeline_stage_flag::compute,
                                layout._holds_mesh_slots ? sg::access_flag::shader_read : sg::access_flag::shader_write);
    };
    if (by_records)
    {
        // the task stage's records, then their scan, cut to the slots and the records held, then each launched mesh
        // workgroup
        if (polyfill.task != nullptr)
        {
            bind_half(*polyfill.task, {int(held), 0, 0});
            if (args == nullptr)
            {
                flush_barriers();
                vkCmdDispatch(_buffer, u32(grid[0]), u32(grid[1]), u32(grid[2]));
            }
            else
            {
                // by the arguments themselves, since a dispatch reads none from the records it writes
                track_buffer_access(*args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
                flush_barriers();
                vkCmdDispatchIndirect(_buffer, args->_buffer, VkDeviceSize(offset_in_bytes));
            }
        }
        bind_half(*polyfill.scan, {int(slots), int(held), 0});
        flush_barriers();
        vkCmdDispatch(_buffer, 1, 1, 1);
        bind_half(polyfill.task != nullptr ? *polyfill.compute : *polyfill.launched, {0, 0, 0});
        track_buffer_access(*records, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
        flush_barriers();
        vkCmdDispatchIndirect(_buffer, records->_buffer, 2 * 4);
    }
    else
    {
        auto const& w = polyfill.workgroup;
        bind_half(*polyfill.compute, {grid[0] * w.x, grid[1] * w.y, grid[2] * w.z});
        flush_barriers();
        vkCmdDispatch(_buffer, u32(grid[0]), u32(grid[1]), u32(grid[2]));
    }
    _dispatch_grid[0] = _dispatch_grid[1] = _dispatch_grid[2] = 0;

    // The list's own compute binding, as it was, for a dispatch after the scope.
    if (_bound_pipeline_layout != nullptr && _bound_compute_pipeline != VK_NULL_HANDLE)
    {
        vkCmdBindPipeline(_buffer, VK_PIPELINE_BIND_POINT_COMPUTE, _bound_compute_pipeline);
        _bound_pipeline_layout->bind_reserved(_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                              bind_debug_window(*_bound_footprint));
        for (isize g = 0; g < _bound_groups.size(); ++g)
            if (auto const* const group = _bound_groups[g]; group != nullptr)
            {
                auto const offset = VkDeviceSize(group->range.offset);
                _ctx._descriptor_functions.cmd_set_descriptor_offsets(_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                                                                      _bound_pipeline_layout->_layout, u32(g), 1,
                                                                      &buffer_index, &offset);
            }
    }
    _bound_debug_window = raster_window;
    _software_set_layout = nullptr;

    // The vertex half draws every corner of every slot, in order, back inside the instance.
    track_buffer_access(*scratch, sg::pipeline_stage_flag::vertex, sg::access_flag::shader_read);
    if (records != nullptr)
        track_buffer_access(*records, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw_barriers(false);
    flush_barriers();
    resume_rendering();
    // behind records, as many corners as the scan counted
    if (records != nullptr)
        vkCmdDrawIndirect(_buffer, records->_buffer, 5 * 4, 1, 0);
    else
        vkCmdDraw(_buffer, u32(groups * polyfill.primitives_per_group * polyfill.corners), 1, 0, 0);
    _mesh_slots = 0;
    _mesh_slots_bytes = 0;
    _task_slots = 0;
    _task_slots_bytes = 0;
}

void vulkan_command_list::raster_draw_indexed(sg::draw_indexed_config const& config)
{
    CC_ASSERT(_in_render_pass, "draw_indexed requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    CC_ASSERT(_bound_index_buffer != nullptr, "draw_indexed requires a bound index buffer");
    CC_ASSERT(config.index_range.offset >= 0 && config.index_range.size >= 0, "index range must be non-negative");
    CC_ASSERT(config.instance_range.offset >= 0 && config.instance_range.size >= 0, "instance range must be "
                                                                                    "non-negative");

    // **An index fetch starts on a 4-byte boundary**, and `index_range.offset` counts indices rather than bytes — so
    // an aligned view is not enough on its own.
    // Metal is the backend that cannot do otherwise, and it answers a misaligned fetch by drawing part of the mesh
    // with no error and no validation message; the rule is sg's so that it fails here too.
    CC_ASSERT(sg::is_aligned_index_fetch(_index_format, _index_view_offset_in_bytes, config.index_range.offset),
              "an odd first index into a 16-bit index buffer starts the fetch off a 4-byte boundary. Use an even "
              "first index, or 32-bit indices — sg::is_aligned_index_fetch answers it without asserting");

    declare_raster_draw_barriers(true);
    flush_barriers();
    resume_rendering();
    vkCmdDrawIndexed(_buffer, u32(config.index_range.size), u32(config.instance_range.size),
                     u32(config.index_range.offset), config.vertex_offset, u32(config.instance_range.offset));
}

void vulkan_command_list::raster_draw_indexed_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes, isize count)
{
    CC_ASSERT(_in_render_pass, "an indirect draw requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    CC_ASSERT(_bound_index_buffer != nullptr, "an indirect indexed draw requires a bound index buffer");
    auto const buffer = std::dynamic_pointer_cast<vulkan_buffer const>(args);
    CC_ASSERT(buffer != nullptr, "indirect draw arguments are not a vulkan buffer");
    CC_ASSERT(!buffer->is_expired(), "indirect draw arguments are a transient buffer used past its epoch");
    static_assert(sizeof(sg::draw_indexed_args) == sizeof(VkDrawIndexedIndirectCommand));

    // The arguments are fetched at DRAW_INDIRECT, before any vertex is.
    track_buffer_access(*buffer, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw_barriers(true);
    flush_barriers();
    resume_rendering();

    // As many records a call as the device takes, which is one without `multiDrawIndirect`.
    auto const stride = isize(sizeof(sg::draw_indexed_args));
    auto const per_call = _ctx.max_draw_indirect_count();
    for (auto i = isize(0); i < count; i += per_call)
        vkCmdDrawIndexedIndirect(_buffer, buffer->_buffer, VkDeviceSize(offset_in_bytes + i * stride),
                                 u32(cc::min(per_call, count - i)), u32(stride));
}

void vulkan_command_list::raster_draw_indexed_indirect_count(sg::raw_buffer_handle const& args,
                                                             isize offset_in_bytes,
                                                             sg::raw_buffer_handle const& count,
                                                             isize count_offset_in_bytes,
                                                             isize max_count)
{
    CC_ASSERT(_in_render_pass, "an indirect draw requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    CC_ASSERT(_bound_index_buffer != nullptr, "an indirect indexed draw requires a bound index buffer");
    auto const buffer = std::dynamic_pointer_cast<vulkan_buffer const>(args);
    auto const count_buffer = std::dynamic_pointer_cast<vulkan_buffer const>(count);
    CC_ASSERT(buffer != nullptr && count_buffer != nullptr, "indirect draw buffers are not vulkan buffers");
    CC_ASSERT(!buffer->is_expired() && !count_buffer->is_expired(), "indirect draw buffers are transient buffers used "
                                                                    "past their epoch");
    // A count spans every record, so it cannot be split across calls the way a count the CPU knows is.
    CC_ASSERTF(max_count <= _ctx.max_draw_indirect_count(), "this device takes at most {} records in one indirect draw",
               _ctx.max_draw_indirect_count());

    track_buffer_access(*buffer, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    track_buffer_access(*count_buffer, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw_barriers(true);
    flush_barriers();
    resume_rendering();
    vkCmdDrawIndexedIndirectCount(_buffer, buffer->_buffer, VkDeviceSize(offset_in_bytes), count_buffer->_buffer,
                                  VkDeviceSize(count_offset_in_bytes), u32(max_count),
                                  u32(sizeof(sg::draw_indexed_args)));
}

void vulkan_command_list::raster_draw_mesh_tasks_indirect(sg::raw_buffer_handle const& args,
                                                          isize offset_in_bytes,
                                                          isize count)
{
    CC_ASSERT(_in_render_pass, "an indirect mesh draw requires an open rendering scope");
    CC_ASSERT(_bound_raster_layout != nullptr, "bind a raster pipeline before drawing");
    CC_ASSERT(_ctx._cmd_draw_mesh_tasks_indirect != nullptr, "an indirect mesh draw needs VK_EXT_mesh_shader");
    auto const buffer = std::dynamic_pointer_cast<vulkan_buffer const>(args);
    CC_ASSERT(buffer != nullptr, "indirect mesh draw arguments are not a vulkan buffer");
    CC_ASSERT(!buffer->is_expired(), "indirect mesh draw arguments are a transient buffer used past its epoch");
    static_assert(sizeof(sg::dispatch_args) == sizeof(VkDrawMeshTasksIndirectCommandEXT));

    track_buffer_access(*buffer, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw_barriers(false);
    flush_barriers();
    resume_rendering();

    // As many records a call as the device takes, as for an indexed draw.
    auto const stride = isize(sizeof(sg::dispatch_args));
    auto const per_call = _ctx.max_draw_indirect_count();
    for (auto i = isize(0); i < count; i += per_call)
        _ctx._cmd_draw_mesh_tasks_indirect(_buffer, buffer->_buffer, VkDeviceSize(offset_in_bytes + i * stride),
                                           u32(cc::min(per_call, count - i)), u32(stride));
}
} // namespace sg::backend::vulkan

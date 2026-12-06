#include <clean-core/common/assert.hh>
#include <clean-core/common/assertf.hh>
#include <clean-core/record/log.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/resource/raw_texture.hh>

namespace sg
{
command_list::~command_list()
{
    // A drop, or the list consumed: a value destroyed later must find its token dead rather than this list.
    end_array_declarations(false);

    // A submit completed and cleared these, so what is left was dropped, and its freezes never happened.
    for (auto const& buffer : _frozen_buffers)
        buffer->freezing().cancel();
    for (auto const& texture : _frozen_textures)
        texture->freezing().cancel();
}

void command_list::raster_set_viewports(cc::span<viewport const> viewports)
{
    CC_ASSERTF(viewports.size() == 1,
               "{} viewports set on a context without sg::feature::multi_viewport, which takes one", viewports.size());
    raster_set_viewport(viewports[0]);
}

void command_list::raster_set_scissors(cc::span<tg::aabb2i const> rects)
{
    CC_ASSERTF(rects.size() == 1, "{} scissors set on a context without sg::feature::multi_viewport, which takes one",
               rects.size());
    raster_set_scissor(rects[0]);
}

array_access_declaration command_list::adopt_array_declaration(u32 id, bool raster)
{
    auto link = std::make_shared<impl::array_declaration_link>(impl::array_declaration_link{
        .list = this,
        .id = id,
        .raster = raster,
    });
    _live_array_declarations.push_back(link);
    return array_access_declaration(cc::move(link));
}

buffer_array_binding command_list::named_buffer_array(cc::string_view name)
{
    CC_ASSERTF(context().holds_array_binding(name, false),
               "an array declaration names '{}', and no binding group layout this context holds has a buffer array of "
               "that name. Is it misspelled, or an array of textures?",
               name);
    return {.name = name};
}

texture_array_binding command_list::named_texture_array(cc::string_view name)
{
    CC_ASSERTF(context().holds_array_binding(name, true),
               "an array declaration names '{}', and no binding group layout this context holds has a texture array of "
               "that name. Is it misspelled, or an array of buffers?",
               name);
    return {.name = name};
}

void command_list::end_array_declaration(impl::array_declaration_link& link)
{
    _live_array_declarations.remove_first_where([&](impl::array_declaration_token const& t) { return t.get() == &link; });
    link.list = nullptr;
    withdraw_array_declaration(link.id);
}

void command_list::end_array_declarations(bool raster_only)
{
    for (auto const& link : _live_array_declarations)
        if (!raster_only || link->raster)
            link->list = nullptr;
    _live_array_declarations.remove_all_where([](impl::array_declaration_token const& t) { return t->list == nullptr; });
}

void command_list::ensure_layout(raw_texture_handle texture, texture_layout layout, cc::optional<subresource_range> range)
{
    CC_ASSERT(texture != nullptr, "ensure_layout: texture is null");
    CC_ASSERT(layout != texture_layout::undefined, "ensure_layout: undefined is not a layout to leave a texture in");
    transition_texture_layout(cc::move(texture), layout, range);
}

void command_list::prepare_for_async(raw_texture_handle texture,
                                     async_direction direction,
                                     cc::optional<subresource_range> range)
{
    CC_ASSERT(texture != nullptr, "prepare_for_async: texture is null");
    ensure_layout(cc::move(texture), context().async_ready_layout(direction), range);
}

void command_list::freeze(raw_buffer_handle buffer)
{
    CC_ASSERT(buffer != nullptr, "freeze: buffer is null");
    CC_ASSERT(!buffer->is_expired(), "freeze: the buffer is expired");
    auto const declared = buffer->freezing().declare(texture_layout::general);
    CC_ASSERT(declared, "freeze: the buffer is frozen already");
    if (!declared)
        return;
    touch_for_freeze(buffer);
    _frozen_buffers.push_back(cc::move(buffer));
}

void command_list::freeze(raw_texture_handle texture, texture_layout layout)
{
    CC_ASSERT(texture != nullptr, "freeze: texture is null");
    CC_ASSERT(!texture->is_expired(), "freeze: the texture is expired");

    // The stages and accesses that read a texture in `layout`, which the transition orders the rest of this list after.
    // Never the ray-tracing stage on a device without it, where naming it is invalid; a later list needs none of this.
    auto const shaders = context().supports(feature::raytracing_pipeline)
                           ? pipeline_stage_flag::vertex | pipeline_stage_flag::fragment | pipeline_stage_flag::compute
                                 | pipeline_stage_flag::raytracing
                           : pipeline_stage_flag::vertex | pipeline_stage_flag::fragment | pipeline_stage_flag::compute;
    auto stages = pipeline_stage_flags();
    auto access = access_flags();
    switch (layout)
    {
    case texture_layout::general:
        stages = shaders | pipeline_stage_flag::copy;
        access = access_flag::shader_read | access_flag::copy_read;
        break;
    case texture_layout::shader_texture:
        stages = shaders;
        access = access_flag::shader_read;
        break;
    case texture_layout::shader_image:
        stages = shaders;
        access = access_flag::storage_read;
        break;
    case texture_layout::depth_readonly:
        stages = shaders | pipeline_stage_flag::depth_stencil_target;
        access = access_flag::depth_read | access_flag::shader_read;
        break;
    case texture_layout::copy_src:
        stages = pipeline_stage_flag::copy;
        access = access_flag::copy_read;
        break;
    default:
        CC_ASSERTF(false, "freeze: a texture is not frozen in layout {}, which is not one it is read in", u32(layout));
        return;
    }

    auto const declared = texture->freezing().declare(layout);
    CC_ASSERT(declared, "freeze: the texture is frozen already");
    if (!declared)
        return;
    freeze_texture_layout(texture, layout, stages, access);
    _frozen_textures.push_back(cc::move(texture));
}

void command_list::freeze_texture_layout(raw_texture_handle texture, texture_layout layout, pipeline_stage_flags, access_flags)
{
    transition_texture_layout(cc::move(texture), layout, {});
}

void command_list::touch_for_freeze(raw_buffer_handle const&)
{
}

debug_marker_scope command_list::debug_marker(cc::string_view name)
{
    auto const inside_rendering = _rendering_formats.has_value();
    _debug_markers.push_back(inside_rendering);
    debug_marker_begin(name, inside_rendering);
    return debug_marker_scope(*this);
}

void command_list::insert_debug_marker(cc::string_view name)
{
    debug_marker_insert(name, _rendering_formats.has_value());
}

void command_list::end_debug_marker()
{
    CC_ASSERT(!_debug_markers.empty(), "a debug marker region ended that this list never opened");
    auto const inside_rendering = _debug_markers.back();
    CC_ASSERT(inside_rendering == _rendering_formats.has_value(), "a debug marker region must end on the side of a "
                                                                  "rendering scope it opened on");
    _debug_markers.remove_back();
    debug_marker_end(inside_rendering);
}

void command_list::debug_marker_begin(cc::string_view, bool)
{
}

void command_list::debug_marker_end(bool)
{
}

void command_list::debug_marker_insert(cc::string_view, bool)
{
}

command_list::command_list(sg::context& ctx, epoch created_in)
  : upload(*this),
    download(*this),
    copy(*this),
    compute(*this),
    raster(*this),
    raytracing(*this),
    query(*this),
    _epoch(created_in),
    _context(&ctx)
{
    // The scopes only store the back-reference; they don't touch any not-yet-constructed member.
}

void command_list::note_render_pass_split(cc::string_view cause, split_remedy remedy)
{
    _stats.add(stat::render_pass_splits);
    if (remedy == split_remedy::none || !context().claim_render_pass_split_warning(cause))
        return;

    auto const advice = remedy == split_remedy::split_scope_between_draws
                          ? cc::string_view("split the scope between those draws")
                          : cc::string_view("record it before the scope opens");

    CC_LOG_WARNING("a rendering scope{}{} was closed and reopened around {}, which costs a store and a reload of every "
                   "target; {}, or turn this off with ctx.metrics.set_render_pass_split_warnings(false). Further "
                   "splits for this cause are counted in the render_pass_splits stat and not reported again",
                   _rendering_target_set.empty() ? "" : " of ", _rendering_target_set, cause, advice);
}
} // namespace sg

sg::impl::stat_counts const& sg::impl::recorded_stats(command_list const& cmd)
{
    return cmd._stats;
}

void sg::impl::end_array_declarations_at_submit(command_list& cmd)
{
    // Silently, as a drop does: no op follows a submit on this list, so a value outliving it has nothing to leak into.
    cmd.end_array_declarations(false);
    CC_ASSERT(cmd._debug_markers.empty(), "a debug marker region is still open at submit");
}

void sg::impl::complete_freezes_at_submit(command_list& cmd)
{
    for (auto const& buffer : cmd._frozen_buffers)
        buffer->freezing().complete();
    for (auto const& texture : cmd._frozen_textures)
        texture->freezing().complete();
    cmd._frozen_buffers.clear();
    cmd._frozen_textures.clear();
}

bool sg::impl::has_freezes(command_list const& cmd)
{
    return !cmd._frozen_buffers.empty() || !cmd._frozen_textures.empty();
}

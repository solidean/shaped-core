#include <clean-core/common/assert.hh>
#include <clean-core/common/log.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/dlss_rr_routine.hh>
#include <shaped-rendering/impl/denoise_images.hh>
#include <shaped-rendering/impl/dlss_ngx.hh>
#include <sr_sgl_shaders.hh>

#include <memory> // std::shared_ptr, which is what reconstruct_history::_member_state is

namespace sr
{
using impl::extent_of;
using impl::is_set;

dlss_options dlss_rr_routine::options_for(reconstruct_settings const& settings)
{
    return {.quality = settings.quality, .exposure = settings.exposure};
}

bool dlss_rr_routine::is_available(sg::context const& ctx)
{
    return impl::dlss_is_available(ctx);
}

dlss_rr_routine::~dlss_rr_routine()
{
    if (_instance == nullptr)
        return;
    _ctx->defer_until_retired([instance = cc::move(_instance)] { impl::dlss_close(instance); });
}

cc::shared_async<cc::unit> dlss_rr_routine::prepare(sg::context& ctx, cc::span<dlss_feature_size const> sizes)
{
    if (sizes.empty() || !impl::dlss_is_available(ctx))
        return cc::make_async_from_value(cc::unit{});
    // Its own open, so the instance outlives the job even should the routine close meanwhile; the cache is the instance's either way.
    return cc::make_async_scheduled(
        [ctx = &ctx, owned = cc::vector<dlss_feature_size>::create_copy_of(sizes)]
        {
            auto const instance = impl::dlss_open(*ctx);
            if (instance != nullptr)
            {
                impl::dlss_make_ahead(*ctx, instance, owned);
                ctx->defer_until_retired([instance] { impl::dlss_close(instance); });
            }
            return cc::unit{};
        });
}

cc::shared_async<cc::unit> dlss_rr_routine::init(sg::routine_init_scope scope)
{
    _ctx = &scope.context();
    // Init runs again on every reload, on the same routine, and the instance outlives it.
    // Every open must be balanced by one close, so a reload keeps the instance it has.
    if (_instance == nullptr)
        _instance = impl::dlss_open(*_ctx);
    if (_instance == nullptr)
        co_return;

    // Without it a call still runs, and reflections reproject as if they lay on the surface.
    auto const copy = sgl_shaders::dlss_specular_hit_distance::main_cs.acquire_pipeline(*_ctx);
    co_await cc::async_settled(copy);
    auto const* const built = copy->try_value();
    if (built != nullptr)
        _specular_hit_distance = *built;
    else
        CC_LOG_ERROR("dlss: the specular hit distance copy did not build, so reflections reproject at the surface");
}

reconstruct_outcome dlss_rr_routine::execute(sg::command_list& cmd,
                                             reconstruct_inputs const& in,
                                             reconstruct_history& history,
                                             dlss_options const& options)
{
    CC_ASSERT(is_set(in.color), "a denoise call needs a colour texture");
    CC_ASSERT(is_set(in.output), "a denoise call needs an output texture");
    CC_ASSERT(in.output.raw() != in.color.raw(), "DLSS needs an output texture other than its input");

    auto const unsupported
        = reconstruct_outcome{.status = reconstruct_status::unsupported, .denoiser = denoise_method::dlss_rr};

    if (!impl::dlss_is_available(cmd.context()))
        return unsupported;

    // The guides are a hard requirement rather than a preference: NGX reads every one of them, and a call without the
    // specular pair is a call this member cannot make.
    // Checked here as well as in the front, because a member is callable directly with its own options.
    if (!required_guides(denoise_method::dlss_rr).without(in.present_guides()).is_empty())
        return unsupported;

    // The routine owns the NGX instance every stream is created under, so it is acquired before any stream is.
    //
    // It declines until a tick has brought it up, exactly as every other member does, even though its init compiles
    // nothing: `try_acquire` reports readiness and never establishes it.
    // `reconstruct_routine::init` prewarms this member, so a caller going through the front pays that tick once.
    auto const self = try_acquire(cmd);
    if (self.is_pending())
        return {.status = reconstruct_status::pending, .denoiser = denoise_method::dlss_rr};
    if (self.is_failed() || self->_instance == nullptr)
        return {.status = reconstruct_status::failed, .denoiser = denoise_method::dlss_rr};

    auto const input_extent = extent_of(in.color);
    auto const output_extent = extent_of(in.output);

    // Both extents, because the feature is built for the pair: NGX fixes `InTargetWidth` at creation, and an output
    // that moved while the traced size rounded to the same value would otherwise keep a feature built for the old one.
    auto restarted = history._prepare(denoise_method::dlss_rr, input_extent, output_extent);

    // `quality` and `hdr` are fixed at creation like the extents, so a change to either is a new stream too.
    auto const* const existing = static_cast<impl::dlss_stream const*>(history._member_state.get());
    if (existing != nullptr && (existing->size.quality != options.quality || existing->size.hdr != options.hdr))
    {
        history._member_state = nullptr;
        history._frame = 0;
        restarted = true;
    }

    // A stream taken from the cache carries its last user's history, so its first evaluation here resets it.
    if (history._member_state == nullptr)
    {
        restarted = true;
        static auto lineages = cc::atomic<u64>(0);
        if (history._lineage == 0)
            history._lineage = lineages.fetch_add(1) + 1;
        auto* const stream = impl::dlss_take_stream(
            cmd, self->_instance,
            {.input_extent = input_extent, .output_extent = output_extent, .quality = options.quality, .hdr = options.hdr},
            history._lineage);
        if (stream == nullptr)
            return {.status = reconstruct_status::failed, .denoiser = denoise_method::dlss_rr, .restarted = restarted};

        // Dropped while the caller is still recording — `_prepare` and the rebuild above both do it — so the stream
        // goes back to the cache once the epoch current at the drop retired, and every frame that evaluated it has finished.
        auto* const ctx = &cmd.context();
        history._member_state = std::shared_ptr<void>(
            stream, [ctx](void* s)
            { ctx->defer_until_retired([s] { impl::dlss_return_stream(static_cast<impl::dlss_stream*>(s)); }); });
    }

    // NGX takes the specular distance alone, in r, where sr's guide holds both lobes'.
    auto specular_hit_distance = sg::texture_2d();
    if (is_set(in.guides.hit_distance) && self->_specular_hit_distance != nullptr)
    {
        auto& ctx = cmd.context();
        specular_hit_distance
            = ctx.transient.create_texture_2d({.format = sg::pixel_format::r32_float,
                                               .width = input_extent[0],
                                               .height = input_extent[1],
                                               .usage = sg::texture_usage::image | sg::texture_usage::texture});
        auto const group = ctx.transient.create_binding_group(
            cmd,
            ctx.cached.acquire_binding_group_layout<sgl_shaders::dlss_specular_hit_distance::dlss_specular_hit_distance_io>(),
            sgl_shaders::dlss_specular_hit_distance::dlss_specular_hit_distance_io{
                .source = in.guides.hit_distance.as_texture_view(),
                .target = specular_hit_distance.as_image_view<sg::pixel_format::r32_float>()});
        cmd.compute.bind_pipeline(*self->_specular_hit_distance);
        cmd.compute.bind_group(0, *group);
        cmd.compute.dispatch_threads(input_extent[0], input_extent[1]);
    }

    auto const evaluated = impl::dlss_evaluate(cmd, *static_cast<impl::dlss_stream*>(history._member_state.get()),
                                               {.color = in.color,
                                                .albedo = in.guides.albedo,
                                                .specular_albedo = in.guides.specular_albedo,
                                                .normal = in.guides.normal,
                                                .roughness = in.guides.roughness,
                                                .depth = in.guides.depth,
                                                .motion = in.guides.motion,
                                                .output = in.output,
                                                .specular_hit_distance = specular_hit_distance,
                                                .world_to_view = in.guides.world_to_view,
                                                .view_to_clip = in.guides.view_to_clip,
                                                .jitter = in.guides.jitter,
                                                .reset = restarted,
                                                .exposure = options.exposure});
    if (!evaluated)
        return {.status = reconstruct_status::failed, .denoiser = denoise_method::dlss_rr, .restarted = restarted};

    ++history._frame;
    return {.status = reconstruct_status::denoised, .denoiser = denoise_method::dlss_rr, .restarted = restarted};
}
} // namespace sr

/// The one read a member's seam makes of a history it is no friend of.
struct sr::impl::reconstruct_history_access
{
    [[nodiscard]] static void const* member_state(sr::reconstruct_history const& history)
    {
        return history._member_state.get();
    }
};

void const* sr::impl::dlss_stream_of(sr::reconstruct_history const& history)
{
    if (history.denoiser() != sr::denoise_method::dlss_rr)
        return nullptr;
    return sr::impl::reconstruct_history_access::member_state(history);
}

std::shared_ptr<cc::atomic<bool> const> sr::impl::dlss_released_flag(sr::reconstruct_history const& history)
{
    if (history.denoiser() != sr::denoise_method::dlss_rr)
        return {};
    auto const* const stream
        = static_cast<sr::impl::dlss_stream const*>(sr::impl::reconstruct_history_access::member_state(history));
    if (stream == nullptr)
        return {};
    return stream->released;
}

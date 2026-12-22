#pragma once

#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/pixel_format.hh>
#include <shaped-graphics/routine/render_routine.hh>
#include <shaped-rendering/fwd.hh>
#include <shaped-rendering/impl/metalfx_passes.hh>
#include <shaped-rendering/reconstruct.hh>
#include <typed-geometry/linalg/vec.hh>

/// Options only the MetalFX denoised scaler has.
struct sr::metalfx_rr_options
{
    /// The multiplier the caller will apply to the image before display, which MetalFX reads from a texel of its own.
    f32 exposure = 1.0f;

    /// What the color is already multiplied by, which MetalFX divides out so its history outlasts a change of it.
    f32 pre_exposure = 1.0f;
};

/// What a denoised scaler is made for: both extents and the format of every texture a call hands it.
struct sr::metalfx_rr_scaler_desc
{
    tg::vec2i input_extent = tg::vec2i(0, 0);
    tg::vec2i output_extent = tg::vec2i(0, 0);
    sg::pixel_format color_format = sg::pixel_format::undefined;
    sg::pixel_format albedo_format = sg::pixel_format::undefined;
    sg::pixel_format specular_albedo_format = sg::pixel_format::undefined;
    sg::pixel_format normal_format = sg::pixel_format::undefined;
    sg::pixel_format roughness_format = sg::pixel_format::undefined;
    /// What MetalFX writes: the output's own format, but `rgba16_float` for an output without `image` usage in neither that nor `rgba32_float`.
    sg::pixel_format output_format = sg::pixel_format::undefined;

    [[nodiscard]] bool operator==(metalfx_rr_scaler_desc const&) const = default;
};

/// Apple MetalFX's temporal denoised scaler (`MTL4FXTemporalDenoisedScaler`): a temporal denoiser that upscales as part
/// of denoising, as `sr::dlss_rr_routine` is on NVIDIA.
///
/// It runs where the build has the Metal backend and the device runs MetalFX's MTL4 denoised scaler; everywhere else
/// it reports `unsupported`.
/// It requires every guide `sr::required_guides(denoise_method::metalfx_rr)` names, and reads `world_to_view` and
/// `view_to_clip` from the guides beside them.
///
/// **Temporal, so it wants this frame's own samples**, with noise that is uncorrelated between pixels, rather than a
/// converging mean.
/// Its scaler lives in the caller's `sr::reconstruct_history`; a new extent or a new format of any texture builds a
/// new one, and a `reset` restarts the one it has.
class sr::metalfx_rr_routine : public sg::render_routine<metalfx_rr_routine>
{
public:
    /// Drops the scaler `prepare` made that no call took.
    ~metalfx_rr_routine() override;

    /// Denoises `in.color` into `in.output`, carrying `history` from call to call.
    ///
    /// `in.output` may be larger than `in.color`, by a ratio `sr::reconstruct_input_extent` produced.
    /// MetalFX writes only an output with both `image` and `render_target` usage; any other is written through an image
    /// of the routine's own and carried across after.
    /// An `image` output in `rgba16_float` or `rgba32_float` is copied by a compute pass, a `render_target` one is drawn
    /// in by `sr::blit_routine` in any renderable format, and one with neither is `failed`.
    [[nodiscard]] static reconstruct_outcome execute(sg::command_list& cmd,
                                                     reconstruct_inputs const& in,
                                                     reconstruct_history& history,
                                                     metalfx_rr_options const& options = {});

    /// What the shared knobs map onto: `exposure` and `pre_exposure`.
    [[nodiscard]] static metalfx_rr_options options_for(reconstruct_settings const& settings);

    /// Makes the scaler `desc` names on a worker, so the first call that needs it takes it instead of making it, 30 to 60 ms.
    /// Ready once it is made, and at once where MetalFX cannot run here.
    ///
    /// **One waits per context**: preparing another drops the one no call took, and preparing the same again returns the same job.
    /// A scaler holds hundreds of megabytes, so prepare the one that comes next, not every one that may.
    /// A call that needs it before it is made makes its own, and the prepared one is dropped.
    [[nodiscard]] static cc::shared_async<cc::unit> prepare(sg::context& ctx, metalfx_rr_scaler_desc const& desc);

    /// Whether this build, `ctx` and its device can run it.
    [[nodiscard]] static bool is_available(sg::context const& ctx);

protected:
    cc::shared_async<cc::unit> init(sg::routine_init_scope scope) override;

private:
    impl::metalfx_passes _passes;
    sg::context const* _ctx = nullptr; ///< set by init
};

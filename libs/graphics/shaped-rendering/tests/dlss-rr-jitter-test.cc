#include "shader_fixtures.hh"
#include "upscale_scene.hh"

#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/dlss_rr_routine.hh>
#include <shaped-rendering/reconstruct.hh>

// DLSS Ray Reconstruction's jitter and motion: the sequence the front hands it, and the signs both are handed in.
//
// Built everywhere and run only where DLSS runs — an RTX adapter on dx12 with the SDK fetched — so it SKIPs on every
// other machine, CI included.
// Each sign test is metalfx-test's for metalfx_rr: the same stream twice, the second with the value flipped, and the
// right sign reconstructs the stripes measurably better.
// Measured on an RTX 5070 Ti (dx12, DLSS 310.9.1): 0.046 with NGX handed the negated jitter, against 0.242 with sr's.
// Measured on a laptop RTX 5070 (dx12, DLSS 310.9.1), the stripes panned 1.5 input pixels a frame:
// 0.067 with NGX handed the negated motion, against 0.152 with sr's, and 0.066 against 0.165 panned vertically.

namespace
{
using namespace sr_test::upscale_scene;

[[nodiscard]] cc::optional<cc::string_view> why_dlss_rr_cannot_run(sg::context const& ctx)
{
    if (!sr::query_reconstruct_support(ctx).dlss_rr)
        return cc::string_view("no DLSS Ray Reconstruction here — the SDK is fetched on request, and it needs an RTX "
                               "adapter on dx12");
    return {};
}

/// The stripes panned `shift` input pixels along x, or along y with the scene turned a quarter, traced at `jitter`.
[[nodiscard]] cc::vector<tg::vec4f> trace_panned(tg::vec2f jitter, f32 shift, bool vertical)
{
    auto pixels = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_in; ++y)
        for (auto x = 0; x < k_in; ++x)
        {
            auto const along = vertical ? f32(y) + 0.5f + jitter[1] : f32(x) + 0.5f + jitter[0];
            auto const across = vertical ? f32(x) + 0.5f + jitter[0] : f32(y) + 0.5f + jitter[1];
            auto const s = scene((along - shift) / f32(k_in), across / f32(k_in));
            pixels.push_back(tg::vec4f(s, s, s, 1));
        }
    return pixels;
}

/// `rmse_against_scene` for `trace_panned`'s scene.
[[nodiscard]] f32 rmse_against_panned(cc::span<tg::vec4f const> pixels, f32 shift, bool vertical)
{
    auto sum = 0.0f;
    auto count = 0;
    for (auto y = 4; y < k_out - 4; ++y)
        for (auto x = 4; x < k_out - 4; ++x)
        {
            auto const along = (f32(vertical ? y : x) + 0.5f) / f32(k_out) - shift / f32(k_in);
            auto const across = (f32(vertical ? x : y) + 0.5f) / f32(k_out);
            auto const d = pixels[y * k_out + x][0] - scene(along, across);
            sum += d * d;
            ++count;
        }
    return tg::sqrt(sum / f32(count));
}

/// The error of dlss_rr's last frame of the stripes panned `speed` input pixels a frame, the motion guide times `guide_sign`.
cc::shared_async<f32> run_panned(sg::context& ctx, f32 speed, bool vertical, f32 guide_sign)
{
    auto const frames = 40;
    auto const color = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const wall = wall_guides::make(ctx, k_in);
    auto const output = make_image(ctx, k_out, sg::pixel_format::rgba32_float);
    auto const settings = sr::reconstruct_settings{.denoiser = sr::denoise_method::dlss_rr, .fresh_samples = true};
    auto history = sr::reconstruct_history();
    auto readback = sg::data_future<tg::vec4f>();
    for (auto frame = 0; frame < frames; ++frame)
    {
        auto const jitter = sr::impl::halton_jitter(u32(frame), tg::vec2i(k_in, k_in), tg::vec2i(k_out, k_out));
        auto const traced = trace_panned(jitter, speed * f32(frame), vertical);
        auto const moved = frame == 0 ? 0.0f : speed * guide_sign;
        auto cmd = ctx.create_command_list();
        wall.upload_to(*cmd, k_in, jitter);
        upload(*cmd, wall.albedo, traced);
        upload(*cmd, color, traced);
        upload(*cmd, wall.motion, filled(k_in, vertical ? tg::vec4f(0, moved, 0, 0) : tg::vec4f(moved, 0, 0, 0)));
        (void)sr::reconstruct_routine::execute(*cmd, {.color = color, .guides = wall.guides(jitter), .output = output},
                                               history, settings);
        if (frame + 1 == frames)
            readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output.raw()));
        ctx.submit_command_list(cc::move(cmd));
        co_await ctx.epochs_in_flight_completion(2);
        ctx.advance_epoch();
    }
    auto const pixels = co_await readback.data();
    co_return rmse_against_panned(pixels, speed * f32(frames - 1), vertical);
}
} // namespace

ASYNC_INVOCABLE_TEST("sr - dlss_rr is handed the halton jitter wherever it runs, at the native scale too",
                     (sg::context_handle const& ctx_h))
{
    REQUIRE(ctx_h != nullptr);
    sg::context const& ctx = *ctx_h;
    if (auto const why = why_dlss_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    auto const out = tg::vec2i(640, 480);
    auto const settings = sr::reconstruct_settings{.denoiser = sr::denoise_method::dlss_rr,
                                                   .scale = sr::render_scale_preset::performance};
    auto const in = sr::reconstruct_input_extent(ctx, settings, out, sr_test::every_guide());
    REQUIRE(in != out);
    CHECK(sr::reconstruct_jitter(ctx, settings, out, 5, sr_test::every_guide()) == sr::impl::halton_jitter(5, in, out));

    // at the native scale the jitter is all that anti-aliases its frame
    auto const native
        = sr::reconstruct_settings{.denoiser = sr::denoise_method::dlss_rr, .scale = sr::render_scale_preset::native};
    REQUIRE(sr::reconstruct_input_extent(ctx, native, out, sr_test::every_guide()) == out);
    CHECK(sr::reconstruct_jitter(ctx, native, out, 5, sr_test::every_guide()) == sr::impl::halton_jitter(5, out, out));
    CHECK(sr::reconstruct_jitter(ctx, native, out, 5, sr_test::every_guide()) != tg::vec2f(0, 0));
    co_return;
}

ASYNC_INVOCABLE_TEST("sr - dlss_rr reconstructs from the jitter the right way round",
                     (sg::context_handle const& ctx_h),
                     exclusive("slib-shader-library"),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_dlss_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    sr::dlss_rr_routine::prewarm(ctx);
    sr::reconstruct_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    (void)co_await ctx.routines.idle_completion();

    auto const honest = co_await run_denoised(ctx, sr::denoise_method::dlss_rr, 32, 0.0f, k_out);
    auto const flipped = co_await run_denoised(ctx, sr::denoise_method::dlss_rr, 32, 0.0f, k_out, -1.0f);
    REQUIRE(honest.last.status == sr::reconstruct_status::denoised);
    REQUIRE(flipped.last.status == sr::reconstruct_status::denoised);

    auto const error = rmse_against_scene(honest.output, 0.0f);
    auto const flipped_error = rmse_against_scene(flipped.output, 0.0f);
    CHECK(error < 0.8f * flipped_error).context(cc::format("dlss_rr {}, flipped jitter {}", error, flipped_error));
    co_await ctx.idle_completion();
}

ASYNC_INVOCABLE_TEST("sr - dlss_rr reprojects along the motion guide the right way round",
                     (sg::context_handle const& ctx_h),
                     exclusive("slib-shader-library"),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_dlss_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    sr::dlss_rr_routine::prewarm(ctx);
    sr::reconstruct_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    (void)co_await ctx.routines.idle_completion();

    for (auto const vertical : {false, true})
    {
        auto const error = co_await run_panned(ctx, 1.5f, vertical, 1.0f);
        auto const flipped_error = co_await run_panned(ctx, 1.5f, vertical, -1.0f);
        CHECK(error < 0.7f * flipped_error)
            .context(cc::format("vertical {}: dlss_rr {}, flipped motion {}", vertical, error, flipped_error));
    }
    co_await ctx.idle_completion();
}

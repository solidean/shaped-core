#include "shader_fixtures.hh"
#include "upscale_scene.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/atrous_denoise_routine.hh>
#include <shaped-rendering/blit_routine.hh>
#include <shaped-rendering/impl/metalfx_backend.hh>
#include <shaped-rendering/metalfx_rr_routine.hh>
#include <shaped-rendering/metalfx_upscale_routine.hh>
#include <shaped-rendering/reconstruct.hh>
#include <typed-geometry/scalar/angle.hh>
#include <typed-geometry/scalar/scalar.hh>

using namespace cc::primitive_defines;

// sr's MetalFX upscaler, encoded through sg's Metal native scope, and the front composing it behind a denoiser; then the
// denoised scaler, sr::metalfx_rr_routine, as a member of the front that upscales by itself.
//
// The image tests are fsr-test's, run against MetalFX: a known pattern traced at a low resolution with the member's own
// jitter sequence, upscaled, and measured against the pattern at the output's pixel centres.
// Each is a comparison between two runs, so it pins a CONVENTION — the jitter's sign, the motion's direction — which a
// run that merely completes cannot catch, since MetalFX renders something plausible either way.
// The scene, tracer and metric are upscale_scene.hh's.

namespace
{
using namespace sr_test::upscale_scene;

cc::shared_async<cc::unit> prewarm(sg::context& ctx)
{
    sr::metalfx_upscale_routine::prewarm(ctx);
    sr::metalfx_rr_routine::prewarm(ctx);
    sr::atrous_denoise_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    sr::reconstruct_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    (void)co_await ctx.routines.idle_completion();
}

struct stream_options
{
    int frames = 24;
    f32 jitter_sign = 1.0f;          ///< -1 hands MetalFX the jitter the wrong way round
    f32 shift_per_frame = 0.0f;      ///< input pixels the scene moves right each frame
    bool honest_motion = true;       ///< false reports a still image whatever moved
    bool renderable_output = false;  ///< an output MetalFX may write itself, rather than through the routine's copy
    bool render_target_only = false; ///< an output with `render_target` and no `image`, drawn in by sr's blit
    bool settle_after_first = false; ///< awaits the routine registry once the first frame is submitted

    /// rgba32_float, or rgba8 or bgra8 sRGB read back decoded to linear.
    sg::pixel_format output_format = sg::pixel_format::rgba32_float;
};

struct stream_result
{
    sr::upscale_outcome first;
    sr::upscale_outcome last;
    cc::vector<tg::vec4f> output;
    f32 last_shift = 0.0f;
};

/// An 8-bit sRGB-encoded channel as the linear value it stands for.
[[nodiscard]] f32 srgb_to_linear(byte encoded)
{
    auto const c = f32(u8(encoded)) / 255.0f;
    return c <= 0.04045f ? c / 12.92f : tg::pow((c + 0.055f) / 1.055f, 2.4f);
}

/// Traces and upscales `options.frames` frames directly through the routine, and reads the last output back.
cc::shared_async<stream_result> run_stream(sg::context& ctx, stream_options options)
{
    auto const color = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const depth = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const motion = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const output = ctx.persistent.create_texture_2d(
        {.format = options.output_format,
         .width = k_out,
         .height = k_out,
         .usage = options.render_target_only
                    ? sg::texture_usage::texture | sg::texture_usage::render_target | sg::texture_usage::copy_src
                : options.renderable_output ? image_usage | sg::texture_usage::render_target
                                            : image_usage});

    auto history = sr::upscale_history();
    auto result = stream_result{};
    auto readback = sg::bytes_future();
    for (auto frame = 0; frame < options.frames; ++frame)
    {
        if (frame == 1 && options.settle_after_first)
            (void)co_await ctx.routines.idle_completion();

        auto const jitter
            = sr::metalfx_upscale_routine::jitter(u32(frame), tg::vec2i(k_in, k_in), tg::vec2i(k_out, k_out));
        auto const shift = options.shift_per_frame * f32(frame);

        // This frame's pixel minus last frame's: a scene moving right moves every pixel right.
        auto const moved = frame > 0 && options.honest_motion ? options.shift_per_frame : 0.0f;

        auto cmd = ctx.create_command_list();
        upload(*cmd, color, trace(jitter, shift));
        upload(*cmd, depth, filled(k_in, tg::vec4f(1, 0, 0, 0)));
        upload(*cmd, motion, filled(k_in, tg::vec4f(moved, 0, 0, 0)));

        result.last = sr::metalfx_upscale_routine::execute(
            *cmd,
            {.color = color, .depth = depth, .motion = motion, .jitter = jitter * options.jitter_sign, .output = output},
            history);
        if (frame == 0)
            result.first = result.last;
        if (frame + 1 == options.frames)
            readback = cmd->download.bytes_from_texture(output.raw());
        ctx.submit_command_list(cc::move(cmd));
        co_await ctx.epochs_in_flight_completion(2);
        ctx.advance_epoch();
        result.last_shift = shift;
    }

    if (options.output_format == sg::pixel_format::rgba32_float)
    {
        auto const pixels = co_await sg::data_future<tg::vec4f>(readback).data();
        for (auto i = isize(0); i < pixels.size(); ++i)
            result.output.push_back(pixels[i]);
        co_return result;
    }

    auto const bgra = options.output_format == sg::pixel_format::bgra8_unorm_srgb;
    CC_ASSERT(bgra || options.output_format == sg::pixel_format::rgba8_unorm_srgb, "run_stream reads back rgba32_float "
                                                                                   "or 8-bit sRGB");
    auto const bytes = co_await readback.bytes();
    for (auto i = isize(0); i + 4 <= bytes.size(); i += 4)
    {
        auto const r = bgra ? bytes[i + 2] : bytes[i];
        auto const b = bgra ? bytes[i] : bytes[i + 2];
        result.output.push_back(tg::vec4f(srgb_to_linear(r), srgb_to_linear(bytes[i + 1]), srgb_to_linear(b),
                                          f32(u8(bytes[i + 3])) / 255.0f));
    }
    co_return result;
}

[[nodiscard]] cc::optional<cc::string_view> why_metalfx_cannot_run(sg::context const& ctx)
{
    if (!sr::query_reconstruct_support(ctx).metalfx)
        return cc::string_view("MetalFX does not run on this build or context");
    return {};
}

[[nodiscard]] cc::optional<cc::string_view> why_metalfx_rr_cannot_run(sg::context const& ctx)
{
    if (!sr::query_reconstruct_support(ctx).metalfx_rr)
        return cc::string_view("MetalFX's denoised scaler does not run on this build or context");
    return {};
}

} // namespace

TEST("sr - metalfx's ratios are fsr's quality modes")
{
    CHECK(sr::metalfx_upscale_routine::ratio_of(sr::render_scale_preset::native) == 1.0f);
    CHECK(sr::metalfx_upscale_routine::ratio_of(sr::render_scale_preset::quality) == 1.5f);
    CHECK(sr::metalfx_upscale_routine::ratio_of(sr::render_scale_preset::balanced) == 1.7f);
    CHECK(sr::metalfx_upscale_routine::ratio_of(sr::render_scale_preset::performance) == 2.0f);
}

TEST("sr - metalfx's jitter covers the pixel and repeats with its phase count")
{
    // A 2x ratio cycles through 8 * 2^2 = 32 phases of Halton (2, 3).
    auto const in = tg::vec2i(k_in, k_in);
    auto const out = tg::vec2i(k_out, k_out);
    auto seen_left = false;
    auto seen_right = false;
    for (auto i = u32(0); i < 32; ++i)
    {
        auto const j = sr::metalfx_upscale_routine::jitter(i, in, out);
        CHECK(tg::abs(j[0]) <= 0.5f);
        CHECK(tg::abs(j[1]) <= 0.5f);
        seen_left = seen_left || j[0] < -0.25f;
        seen_right = seen_right || j[0] > 0.25f;
    }
    CHECK(seen_left);
    CHECK(seen_right);
    CHECK(sr::metalfx_upscale_routine::jitter(3, in, out) == sr::metalfx_upscale_routine::jitter(35, in, out));
}

ASYNC_INVOCABLE_TEST("sr - automatic picks metalfx on metal, and traces smaller", (sg::context_handle const& ctx_h))
{
    REQUIRE(ctx_h != nullptr);
    sg::context const& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    auto const out = tg::vec2i(640, 480);
    auto const performance = sr::reconstruct_settings{.denoiser = sr::denoise_method::atrous,
                                                      .scale = sr::render_scale_preset::performance};
    CHECK(sr::resolve_upscale_method(ctx, performance, sr_test::every_guide()) == sr::upscale_method::metalfx);
    CHECK(sr::reconstruct_input_extent(ctx, performance, out, sr_test::every_guide()) == tg::vec2i(320, 240));
    CHECK(sr::reconstruct_jitter(ctx, performance, out, 5, sr_test::every_guide())
          == sr::metalfx_upscale_routine::jitter(5, tg::vec2i(320, 240), out));
    co_return;
}

ASYNC_INVOCABLE_TEST("sr - metalfx reconstructs from the jitter the right way round",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const honest = co_await run_stream(ctx, {});
    REQUIRE(honest.last.status == sr::reconstruct_status::denoised);
    auto const flipped = co_await run_stream(ctx, {.jitter_sign = -1.0f});
    REQUIRE(flipped.last.status == sr::reconstruct_status::denoised);

    // Measured on an M4: 0.044 against 0.181 with the sign flipped.
    auto const error = rmse_against_scene(honest.output, 0.0f);
    auto const flipped_error = rmse_against_scene(flipped.output, 0.0f);
    CHECK(error < 0.8f * flipped_error).context(cc::format("metalfx {}, flipped jitter {}", error, flipped_error));
}

ASYNC_INVOCABLE_TEST("sr - metalfx follows a moving image through its motion vectors",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    // The same drifting scene twice: told how it moved, and told nothing moved.
    auto const honest = co_await run_stream(ctx, {.shift_per_frame = 0.75f});
    auto const still = co_await run_stream(ctx, {.shift_per_frame = 0.75f, .honest_motion = false});
    REQUIRE(honest.last.status == sr::reconstruct_status::denoised);

    auto const honest_error = rmse_against_scene(honest.output, honest.last_shift);
    auto const still_error = rmse_against_scene(still.output, still.last_shift);
    CHECK(honest_error < 0.75f * still_error)
        .context(cc::format("honest motion {}, no motion {}", honest_error, still_error));
}

ASYNC_INVOCABLE_TEST("sr - metalfx writes a renderable output itself, and the same image as through its copy",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const direct = co_await run_stream(ctx, {.renderable_output = true});
    auto const copied = co_await run_stream(ctx, {});
    REQUIRE(direct.last.status == sr::reconstruct_status::denoised);
    REQUIRE(copied.last.status == sr::reconstruct_status::denoised);

    auto largest = 0.0f;
    for (auto i = isize(0); i < direct.output.size(); ++i)
        largest = cc::max(largest, tg::abs(direct.output[i][0] - copied.output[i][0]));
    CHECK(largest < 1e-3f).context(cc::format("largest difference {}", largest));
}

// MetalFX writes only an output it may both render to and write from a shader, and the copy only one it may write as an
// image; one with `render_target` alone gets the staged image drawn in by sr's blit routine.
ASYNC_INVOCABLE_TEST("sr - metalfx draws into an output with render_target but no image, and matches the copy",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    // The blit is registered by its first acquire, so that frame declines; prewarming its format keeps every frame ready.
    sr::blit_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    (void)co_await ctx.routines.idle_completion();

    auto const target_only = co_await run_stream(ctx, {.render_target_only = true});
    auto const copied = co_await run_stream(ctx, {});
    REQUIRE(target_only.last.status == sr::reconstruct_status::denoised);
    REQUIRE(copied.last.status == sr::reconstruct_status::denoised);

    auto largest = 0.0f;
    for (auto i = isize(0); i < target_only.output.size(); ++i)
        largest = cc::max(largest, tg::abs(target_only.output[i][0] - copied.output[i][0]));
    CHECK(largest < 1e-3f).context(cc::format("largest difference {}", largest));
}

// The usual render-target-only output is sRGB, which no image may be; MetalFX writes a float image, drawn in after.
ASYNC_INVOCABLE_TEST("sr - metalfx draws into an srgb render target, and matches the copy",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);
    sr::blit_routine::prewarm(ctx, sg::pixel_format::rgba8_unorm_srgb);
    (void)co_await ctx.routines.idle_completion();

    auto const srgb
        = co_await run_stream(ctx, {.render_target_only = true, .output_format = sg::pixel_format::rgba8_unorm_srgb});
    auto const copied = co_await run_stream(ctx, {});
    REQUIRE(srgb.last.status == sr::reconstruct_status::denoised);
    REQUIRE(copied.last.status == sr::reconstruct_status::denoised);

    // One 8-bit step near the scene's brightest 0.9 is about 0.008 in linear.
    auto largest = 0.0f;
    for (auto i = isize(0); i < srgb.output.size(); ++i)
        largest = cc::max(largest, tg::abs(srgb.output[i][0] - copied.output[i][0]));
    CHECK(largest < 0.01f).context(cc::format("largest difference {}", largest));
}

// A blit not yet built declines before MetalFX encodes, so the pending frame leaves no history behind.
// bgra8_unorm_srgb is a format no other test in this binary prewarms, so its first call is the one that registers it.
ASYNC_INVOCABLE_TEST("sr - metalfx is pending until its blit is built, and that frame encodes nothing",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const result = co_await run_stream(ctx, {.frames = 2,
                                                  .render_target_only = true,
                                                  .settle_after_first = true,
                                                  .output_format = sg::pixel_format::bgra8_unorm_srgb});
    CHECK(result.first.status == sr::reconstruct_status::pending);
    CHECK(result.last.status == sr::reconstruct_status::denoised);
    CHECK(result.last.restarted);
}

ASYNC_INVOCABLE_TEST("sr - the front upscales through metalfx behind a denoiser",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const color = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const depth = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const motion = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const output = make_image(ctx, k_out, sg::pixel_format::rgba32_float);

    auto history = sr::reconstruct_history();
    auto const run = [&](sr::denoise_method denoiser)
    {
        auto cmd = ctx.create_command_list();
        upload(*cmd, color, trace(tg::vec2f(0, 0), 0.0f));
        upload(*cmd, depth, filled(k_in, tg::vec4f(1, 0, 0, 0)));
        upload(*cmd, motion, filled(k_in, tg::vec4f(0, 0, 0, 0)));
        auto const outcome = sr::reconstruct_routine::execute(
            *cmd, {.color = color, .guides = {.depth = depth, .motion = motion}, .output = output}, history,
            {.denoiser = denoiser, .scale = sr::render_scale_preset::performance});
        ctx.submit_command_list(cc::move(cmd));
        ctx.advance_epoch();
        return outcome;
    };

    auto const first = run(sr::denoise_method::atrous);
    REQUIRE(first.status == sr::reconstruct_status::denoised);
    CHECK(first.denoiser == sr::denoise_method::atrous);
    CHECK(first.upscaler == sr::upscale_method::metalfx);
    CHECK(first.restarted);
    CHECK(!run(sr::denoise_method::atrous).restarted);
    co_await ctx.idle_completion();
}

ASYNC_INVOCABLE_TEST("sr - automatic picks metalfx_rr for fresh samples, and it upscales by itself",
                     (sg::context_handle const& ctx_h))
{
    REQUIRE(ctx_h != nullptr);
    sg::context const& ctx = *ctx_h;
    if (auto const why = why_metalfx_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    auto const out = tg::vec2i(640, 480);
    auto const settings = sr::reconstruct_settings{.denoiser = sr::denoise_method::automatic,
                                                   .scale = sr::render_scale_preset::performance,
                                                   .fresh_samples = true};
    CHECK(sr::resolve_denoise_method(ctx, settings, sr_test::every_guide()) == sr::denoise_method::metalfx_rr);
    CHECK(sr::resolve_upscale_method(ctx, settings, sr_test::every_guide()) == sr::upscale_method::none);
    CHECK(sr::reconstruct_input_extent(ctx, settings, out, sr_test::every_guide()) == tg::vec2i(320, 240));
    CHECK(sr::reconstruct_jitter(ctx, settings, out, 5, sr_test::every_guide())
          == sr::metalfx_upscale_routine::jitter(5, tg::vec2i(320, 240), out));
    co_return;
}

ASYNC_INVOCABLE_TEST("sr - metalfx_rr denoises and upscales a noisy stream through the front",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    // Uniform noise of +-30% of the lighting; 32 frames of a still scene should leave little of it beyond what the
    // upscale alone loses, which the same stream without noise measures.
    auto const clean = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 32, 0.0f, k_out);
    auto const result = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 32, 0.3f, k_out);
    REQUIRE(clean.last.status == sr::reconstruct_status::denoised);
    REQUIRE(result.last.status == sr::reconstruct_status::denoised);
    CHECK(result.first.restarted);
    CHECK(!result.last.restarted);
    CHECK(result.last.denoiser == sr::denoise_method::metalfx_rr);
    CHECK(result.last.upscaler == sr::upscale_method::none);

    auto const clean_error = rmse_against_scene(clean.output, 0.0f);
    auto const error = rmse_against_scene(result.output, 0.0f);
    // Measured on an M4: 0.091 with noise against 0.088 without.
    CHECK(error < clean_error + 0.02f).context(cc::format("metalfx_rr {} with noise, {} without", error, clean_error));

    // The jitter's sign is the upscaler's, which a stream handed it the other way round shows.
    auto const flipped = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 32, 0.0f, k_out, -1.0f);
    auto const flipped_error = rmse_against_scene(flipped.output, 0.0f);
    CHECK(clean_error < 0.8f * flipped_error)
        .context(cc::format("metalfx_rr {}, flipped jitter {}", clean_error, flipped_error));
    co_await ctx.idle_completion();
}

ASYNC_INVOCABLE_TEST("sr - metalfx_rr takes the scaler prepared for it, and only the last one prepared waits",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    // run_denoised's stream: every texture rgba32_float but the roughness wall_guides makes.
    auto const guides = wall_guides::make(ctx, k_in).guides(tg::vec2f(0, 0));
    auto const upscaling = sr::metalfx_rr_scaler_desc{
        .input_extent = tg::vec2i(k_in, k_in),
        .output_extent = tg::vec2i(k_out, k_out),
        .color_format = sg::pixel_format::rgba32_float,
        .albedo_format = guides.albedo.raw()->format(),
        .specular_albedo_format = guides.specular_albedo.raw()->format(),
        .normal_format = guides.normal.raw()->format(),
        .roughness_format = guides.roughness.raw()->format(),
        .output_format = sg::pixel_format::rgba32_float,
    };
    auto native = upscaling;
    native.output_extent = native.input_extent;

    co_await sr::metalfx_rr_routine::prepare(ctx, native);
    CHECK(sr::impl::metalfx_denoised_stream_waits(ctx, native));

    auto const job = sr::metalfx_rr_routine::prepare(ctx, upscaling);
    CHECK(sr::metalfx_rr_routine::prepare(ctx, upscaling) == job);
    co_await job;
    CHECK(!sr::impl::metalfx_denoised_stream_waits(ctx, native));
    REQUIRE(sr::impl::metalfx_denoised_stream_waits(ctx, upscaling));

    // A stream of another size leaves it waiting; its own takes it.
    auto const other = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 1, 0.0f, k_in);
    CHECK(other.last.status == sr::reconstruct_status::denoised);
    CHECK(sr::impl::metalfx_denoised_stream_waits(ctx, upscaling));
    auto const taking = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 4, 0.0f, k_out);
    CHECK(taking.last.status == sr::reconstruct_status::denoised);
    CHECK(taking.first.restarted);
    CHECK(!taking.last.restarted);
    CHECK(!sr::impl::metalfx_denoised_stream_waits(ctx, upscaling));

    // Needed before it is made, the call makes its own, and nothing is left waiting.
    auto const late = sr::metalfx_rr_routine::prepare(ctx, upscaling);
    auto const hurried = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 1, 0.0f, k_out);
    CHECK(hurried.last.status == sr::reconstruct_status::denoised);
    co_await late;
    CHECK(!sr::impl::metalfx_denoised_stream_waits(ctx, upscaling));
    co_await ctx.idle_completion();
}

ASYNC_INVOCABLE_TEST("sr - metalfx_rr runs at the native extent too",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const result = co_await run_denoised(ctx, sr::denoise_method::metalfx_rr, 8, 0.3f, k_in);
    CHECK(result.last.status == sr::reconstruct_status::denoised);
    co_await ctx.idle_completion();
}

namespace
{
/// The error metalfx_rr ends 40 frames of a still, noisy scene with, against the scene at the last frame's exposure.
/// The color is multiplied by an exposure that climbs `stops_per_frame` and ends at `last_stops`.
cc::shared_async<f32> error_under_exposure(sg::context& ctx, f32 last_stops, f32 stops_per_frame, bool told)
{
    constexpr auto frames = 40;
    auto const color = make_image(ctx, k_in, sg::pixel_format::rgba32_float);
    auto const wall = wall_guides::make(ctx, k_in);
    auto const output = make_image(ctx, k_out, sg::pixel_format::rgba32_float);
    auto history = sr::reconstruct_history();
    auto readback = sg::data_future<tg::vec4f>();
    // the scene is as bright as the last exposure shows it well, so the color handed in is always near display range
    auto const scene_scale = tg::pow(2.0f, -last_stops);
    for (auto frame = 0; frame < frames; ++frame)
    {
        auto const exposure = tg::pow(2.0f, last_stops + stops_per_frame * f32(frame + 1 - frames));
        auto const jitter = sr::impl::halton_jitter(u32(frame), tg::vec2i(k_in, k_in), tg::vec2i(k_out, k_out));
        auto lit = trace_noisy(jitter, frame, 0.3f);
        for (auto& p : lit)
        {
            auto const v = p[0] * scene_scale * exposure;
            p = tg::vec4f(v, v, v, 1);
        }
        auto cmd = ctx.create_command_list();
        wall.upload_to(*cmd, k_in, jitter);
        upload(*cmd, color, lit);
        auto const outcome = sr::reconstruct_routine::execute(
            *cmd, {.color = color, .guides = wall.guides(jitter), .output = output}, history,
            {.denoiser = sr::denoise_method::metalfx_rr, .fresh_samples = true, .pre_exposure = told ? exposure : 1.0f});
        CHECK(outcome.status == sr::reconstruct_status::denoised);
        if (frame + 1 == frames)
            readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output.raw()));
        ctx.submit_command_list(cc::move(cmd));
        co_await ctx.epochs_in_flight_completion(2);
        ctx.advance_epoch();
    }
    co_return rmse_against_scene(co_await readback.data(), 0.0f);
}
} // namespace

ASYNC_INVOCABLE_TEST("sr - metalfx_rr keeps its history through a changing exposure it is told of",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    if (auto const why = why_metalfx_rr_cannot_run(ctx); why.has_value())
        SKIP(why.value());

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const steady = co_await error_under_exposure(ctx, 0.0f, 0.0f, false);

    // from a sunlit scene's exposure to a dark cave's, the scale is undone whole
    for (auto const last_stops : {-20.0f, -15.0f, 0.0f, 12.0f})
    {
        auto const error = co_await error_under_exposure(ctx, last_stops, 0.0f, true);
        CHECK(error < steady + 0.02f).context(cc::format("at {} stops {}, unscaled {}", last_stops, error, steady));
    }

    // 3 stops a second at 60 Hz, as an eye adapts
    for (auto const per_frame : {0.05f, -0.05f})
    {
        auto const untold = co_await error_under_exposure(ctx, -15.0f, per_frame, false);
        auto const told = co_await error_under_exposure(ctx, -15.0f, per_frame, true);
        CHECK(told < 0.6f * untold).context(cc::format("{} stops a frame: told {}, untold {}", per_frame, told, untold));
        CHECK(told < steady + 0.03f).context(cc::format("{} stops a frame: told {}, steady {}", per_frame, told, steady));
    }
    co_await ctx.idle_completion();
}

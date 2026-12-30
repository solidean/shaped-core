#include "shader_fixtures.hh"
#include "texel_formats.hh"

#include <clean-core/common/utility.hh>
#include <clean-core/string/format.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/atomic.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/atrous_denoise_routine.hh>
#include <shaped-rendering/dlss_rr_routine.hh>
#include <shaped-rendering/impl/dlss_ngx.hh>
#include <shaped-rendering/impl/nrd_instance.hh>
#include <shaped-rendering/reconstruct.hh>
#include <shaped-rendering/shaders.hh>
#include <shaped-rendering/svgf_denoise_routine.hh>
#include <shaped-shader-library/shader_library.hh>
#include <typed-geometry/scalar/scalar.hh>

#include <type_traits>

using namespace cc::primitive_defines;

// sr's denoise front and both of its native members.
//
// What these pin is the policy the front applies — which member `automatic` picks, and that a named member it cannot
// run is refused rather than replaced — plus each member's own behaviour.
// For à-trous, the three properties that make it safe to put on a converging mean: a flat image stays flat, an edge in
// the guides survives, and a deep mean is left almost alone.
// For SVGF, that a stream converges, that it follows a moving image through its motion vectors, and that a depth jump
// or an explicit reset drops the history rather than ghosting it.

static_assert(!std::is_copy_constructible_v<sr::reconstruct_history>, "copying a history would fork it");
static_assert(std::is_nothrow_move_constructible_v<sr::reconstruct_history>,
              "a history lives in per-view records that move");

namespace
{
constexpr int k_size = 32;

constexpr auto image_usage
    = sg::texture_usage::texture | sg::texture_usage::image | sg::texture_usage::copy_dst | sg::texture_usage::copy_src;

/// A per-pixel pseudo-random value in [-1, 1], the same on every run.
[[nodiscard]] f32 noise_at(int x, int y)
{
    auto h = u32(x) * 73856093u ^ u32(y) * 19349663u;
    h ^= h >> 13;
    h *= 0x5bd1e995u;
    h ^= h >> 15;
    return f32(h & 0xffffu) / 32767.5f - 1.0f;
}

[[nodiscard]] sg::texture_2d make_image(sg::context& ctx)
{
    return ctx.persistent.create_texture_2d(
        {.format = sg::pixel_format::rgba32_float, .width = k_size, .height = k_size, .usage = image_usage});
}

/// Two flat halves split at x == k_size / 2 — the image a denoiser should return.
[[nodiscard]] f32 clean_value(int x)
{
    return x < k_size / 2 ? 0.2f : 0.8f;
}

[[nodiscard]] cc::vector<tg::vec4f> clean_halves()
{
    auto pixels = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto const v = clean_value(x);
            pixels.push_back(tg::vec4f(v, v, v, 1));
        }
    return pixels;
}

/// The halves with noise of `amplitude` on top — a one-sample estimate of them.
[[nodiscard]] cc::vector<tg::vec4f> noisy_halves(f32 amplitude)
{
    auto pixels = clean_halves();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto& p = pixels[y * k_size + x];
            auto const v = p[0] + amplitude * noise_at(x, y);
            p = tg::vec4f(v, v, v, 1);
        }
    return pixels;
}

/// The alpha a denoised image must hand back untouched: distinct per pixel, and nothing any pass computes.
/// A member that wrote a constant, or leaked SVGF's per-pass variance, disagrees with this everywhere.
[[nodiscard]] f32 marker_alpha(int x, int y)
{
    return f32(x + y * k_size) / f32(k_size * k_size);
}

/// `pixels` with that marker in alpha.
[[nodiscard]] cc::vector<tg::vec4f> with_marker_alpha(cc::span<tg::vec4f const> pixels)
{
    auto out = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto const p = pixels[y * k_size + x];
            out.push_back(tg::vec4f(p[0], p[1], p[2], marker_alpha(x, y)));
        }
    return out;
}

/// The worst disagreement between an output's alpha and the marker it was given.
[[nodiscard]] f32 worst_alpha_drift(cc::span<tg::vec4f const> pixels)
{
    auto worst = 0.0f;
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
            worst = cc::max(worst, tg::abs(pixels[y * k_size + x][3] - marker_alpha(x, y)));
    return worst;
}

/// A normal guide with the same split as the halves, so the edge is in the geometry as well as the colour.
[[nodiscard]] cc::vector<tg::vec4f> split_normals()
{
    auto pixels = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
            pixels.push_back(x < k_size / 2 ? tg::vec4f(1, 0, 0, 0) : tg::vec4f(0, 1, 0, 0));
    return pixels;
}

[[nodiscard]] f32 rmse_against_clean(cc::span<tg::vec4f const> pixels)
{
    auto sum = 0.0f;
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto const d = pixels[y * k_size + x][0] - clean_value(x);
            sum += d * d;
        }
    return tg::sqrt(sum / f32(k_size * k_size));
}

void upload(sg::command_list& cmd, sg::texture_2d const& tex, cc::span<tg::vec4f const> pixels)
{
    cmd.upload.bytes_to_texture(tex.raw(), pixels.as_bytes());
}

/// Brings the members up before a list opens, so the first call does not decline.
///
/// `dlss_rr` is here even though it compiles nothing: `try_acquire` reports rather than initializes, so a routine
/// nothing has ticked reads as pending whatever its init does.
/// The native members compile for the format of the output they write, which is every test's `make_image`.
cc::shared_async<cc::unit> prewarm(sg::context& ctx)
{
    sr::atrous_denoise_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    sr::svgf_denoise_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    sr::dlss_rr_routine::prewarm(ctx);
    sr::reconstruct_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    (void)co_await ctx.routines.idle_completion();
}

/// Uploads `color` (and `normals`, when given), runs one front call with `settings`, and reads the output back.
struct denoise_run
{
    sr::reconstruct_outcome outcome;
    cc::vector<tg::vec4f> output;
};

cc::shared_async<denoise_run> run_once(sg::context& ctx,
                                       cc::span<tg::vec4f const> color,
                                       cc::span<tg::vec4f const> normals,
                                       sr::reconstruct_settings settings,
                                       u32 sample_count,
                                       sr::reconstruct_history& history)
{
    auto const color_tex = make_image(ctx);
    auto const output_tex = make_image(ctx);
    auto normal_tex = sg::texture_2d();
    if (!normals.empty())
        normal_tex = make_image(ctx);

    // The output starts as a sentinel, so a call that should not have written anything is checkable.
    auto const sentinel = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(-7, -7, -7, -7));

    auto cmd = ctx.create_command_list();
    upload(*cmd, color_tex, color);
    upload(*cmd, output_tex, sentinel);
    if (!normals.empty())
        upload(*cmd, normal_tex, normals);

    auto const outcome = sr::reconstruct_routine::execute(*cmd,
                                                          {
                                                              .color = color_tex,
                                                              .guides = {.normal = normal_tex},
                                                              .output = output_tex,
                                                              .sample_count = sample_count,
                                                          },
                                                          history, settings);
    auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output_tex.raw()));
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();

    auto const pixels = co_await readback.data();
    auto result = denoise_run{.outcome = outcome};
    for (auto i = isize(0); i < pixels.size(); ++i)
        result.output.push_back(pixels[i]);
    co_return result;
}

/// run_once with an albedo guide as well, which OIDN requires: a flat grey.
cc::shared_async<denoise_run> run_once_with_albedo(sg::context& ctx,
                                                   cc::span<tg::vec4f const> color,
                                                   cc::span<tg::vec4f const> normals,
                                                   sr::reconstruct_settings settings,
                                                   sr::reconstruct_history& history)
{
    auto const color_tex = make_image(ctx);
    auto const output_tex = make_image(ctx);
    auto const normal_tex = make_image(ctx);
    auto const albedo_tex = make_image(ctx);
    auto const albedo = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(0.5f, 0.5f, 0.5f, 1));

    auto cmd = ctx.create_command_list();
    upload(*cmd, color_tex, color);
    upload(*cmd, normal_tex, normals);
    upload(*cmd, albedo_tex, albedo);
    auto const outcome = sr::reconstruct_routine::execute(*cmd,
                                                          {
                                                              .color = color_tex,
                                                              .guides = {.albedo = albedo_tex, .normal = normal_tex},
                                                              .output = output_tex,
                                                          },
                                                          history, settings);
    auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output_tex.raw()));
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();

    auto const pixels = co_await readback.data();
    auto result = denoise_run{.outcome = outcome};
    for (auto i = isize(0); i < pixels.size(); ++i)
        result.output.push_back(pixels[i]);
    co_return result;
}

constexpr auto atrous_settings = sr::reconstruct_settings{.denoiser = sr::denoise_method::atrous};
} // namespace

// The two spellings of "default" have to agree: a member called directly with `{}` and the same member reached
// through the front with default settings must be the same filter.
// Nothing else notices when they drift — both spellings compile, and each looks right on its own.
TEST("sr - options_for at default settings equals the member's own defaults")
{
    auto const settings = sr::reconstruct_settings{};

    auto const atrous = sr::atrous_denoise_routine::options_for(settings);
    auto const atrous_default = sr::atrous_options{};
    CHECK(atrous.iterations == atrous_default.iterations);
    CHECK(atrous.luminance_sigma == atrous_default.luminance_sigma);
    CHECK(atrous.normal_power == atrous_default.normal_power);
    CHECK(atrous.depth_sigma == atrous_default.depth_sigma);
    CHECK(atrous.demodulate_albedo == atrous_default.demodulate_albedo);

    auto const svgf = sr::svgf_denoise_routine::options_for(settings);
    auto const svgf_default = sr::svgf_options{};
    CHECK(svgf.iterations == svgf_default.iterations);
    CHECK(svgf.luminance_sigma == svgf_default.luminance_sigma);
    CHECK(svgf.normal_power == svgf_default.normal_power);
    CHECK(svgf.depth_sigma == svgf_default.depth_sigma);
    CHECK(svgf.color_alpha_min == svgf_default.color_alpha_min);
    CHECK(svgf.moments_alpha_min == svgf_default.moments_alpha_min);
    CHECK(svgf.max_history == svgf_default.max_history);
    CHECK(svgf.spatial_variance_below == svgf_default.spatial_variance_below);
    CHECK(svgf.normal_similarity == svgf_default.normal_similarity);
    CHECK(svgf.depth_similarity == svgf_default.depth_similarity);
}

ASYNC_INVOCABLE_TEST("sr - denoise automatic resolves to a supported member",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context const& ctx = *ctx_h;

    auto const support = sr::query_reconstruct_support(ctx);
    CHECK(support.atrous);

    // A caller feeding fresh frames gets the best temporal member.
    // One denoising a converging mean never does, since a temporal member's history would double-count what the mean
    // already averaged.
    auto const on_a_mean = sr::reconstruct_settings{.denoiser = sr::denoise_method::automatic};
    auto const on_fresh_frames
        = sr::reconstruct_settings{.denoiser = sr::denoise_method::automatic, .fresh_samples = true};
    CHECK(support.svgf);
    CHECK(sr::resolve_denoise_method(ctx, on_a_mean, sr_test::every_guide()) == sr::denoise_method::atrous);

    // WHICH temporal member `automatic` picks depends on the machine: a vendor member outranks
    // the native one where its SDK was fetched and the adapter carries it, and svgf is what everything else gets.
    // Asserting `svgf` outright would have been a test that passes only where no vendor member is present.
    //
    // Written as the whole ORDER rather than as one name, because naming the runner-up is a test that passes only on
    // the machines where no better member is present.
    auto const temporal = sr::resolve_denoise_method(ctx, on_fresh_frames, sr_test::every_guide());
    auto const expected = support.dlss_rr    ? sr::denoise_method::dlss_rr
                        : support.metalfx_rr ? sr::denoise_method::metalfx_rr
                        : support.fsr_rr     ? sr::denoise_method::fsr_rr
                        : support.nrd        ? sr::denoise_method::nrd
                                             : sr::denoise_method::svgf;
    CHECK(temporal == expected)
        .context(cc::format("supported: dlss_rr {}, metalfx_rr {}, fsr_rr {}, nrd {}", support.dlss_rr,
                            support.metalfx_rr, support.fsr_rr, support.nrd));
    CHECK(sr::is_temporal(temporal));

    // A named member resolves to itself whether or not it is supported: refusing it is execute's job, and it must
    // not be quietly exchanged for another.
    auto const dlss = sr::reconstruct_settings{.denoiser = sr::denoise_method::dlss_rr};
    CHECK(sr::resolve_denoise_method(ctx, dlss, sr_test::every_guide()) == sr::denoise_method::dlss_rr);

    // A denoiser works at one ratio: with no upscaler behind it, it answers the output's own size at every preset.
    auto const scaled = sr::reconstruct_settings{.denoiser = sr::denoise_method::atrous,
                                                 .upscaler = sr::upscale_method::none,
                                                 .scale = sr::render_scale_preset::performance};
    CHECK(sr::reconstruct_input_extent(ctx, scaled, tg::vec2i(640, 480), sr_test::every_guide()) == tg::vec2i(640, 480));

    // ...and what an upscaling member answers depends on whether THIS device can run it, so both arms are pinned.
    // Asserting `!support.dlss_rr` instead would be the same mistake the temporal order above avoids: a test that
    // passes only on the machines where the SDK is absent, and fails on the ones it was written for.
    auto const dlss_scaled = sr::reconstruct_settings{.denoiser = sr::denoise_method::dlss_rr,
                                                      .scale = sr::render_scale_preset::performance,
                                                      .fresh_samples = true};
    auto const dlss_extent = sr::reconstruct_input_extent(ctx, dlss_scaled, tg::vec2i(640, 480), sr_test::every_guide());
    if (support.dlss_rr)
        CHECK(dlss_extent == tg::vec2i(320, 240)).context("performance halves each axis");
    else
        // A caller that traced smaller for a call about to be refused would composite a half-resolution image into a
        // full-resolution output.
        CHECK(dlss_extent == tg::vec2i(640, 480)).context("a member this device cannot run does not upscale");

    // `automatic` walks what the CALLER can feed, not what the device can run.
    // The guides here are what a caller with no specular pair has, which every vendor member requires and svgf does
    // not — so the answer is svgf however good the hardware is.
    // Resolving on device support alone would name a vendor member that `execute` then refuses for the missing
    // guide, and the caller would get no denoising at all rather than the best member its inputs support.
    using g = sr::reconstruct_guide;
    auto const without_specular = g::albedo | g::normal | g::depth | g::motion;
    CHECK(sr::resolve_denoise_method(ctx, on_fresh_frames, without_specular) == sr::denoise_method::svgf)
        .context("a member whose required guides are missing is not what automatic picks");

    // And the extent follows it: a member that will be refused answers the output's own size, whichever of the two
    // reasons refuses it.
    CHECK(sr::reconstruct_input_extent(ctx, dlss_scaled, tg::vec2i(640, 480), without_specular) == tg::vec2i(640, 480))
        .context("a member the caller cannot feed does not upscale either");

    // Dropping motion as well leaves the spatial members, so the temporal ask degrades rather than failing.
    CHECK(sr::resolve_denoise_method(ctx, on_fresh_frames, g::albedo | g::normal) == sr::denoise_method::atrous);
    co_return;
}

ASYNC_INVOCABLE_TEST("sr - denoise refuses a named member it cannot run and writes nothing",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // Logged once per process, and it is the one line that tells a person why their image is still noisy.
    nx::allow_warnings("denoiser 'dlss_rr' did not run");

    auto history = sr::reconstruct_history();
    auto const run
        = co_await run_once(ctx, noisy_halves(0.1f), {}, {.denoiser = sr::denoise_method::dlss_rr}, 1, history);
    CHECK(run.outcome.status == sr::reconstruct_status::unsupported);
    CHECK(run.outcome.denoiser == sr::denoise_method::dlss_rr);
    REQUIRE(run.output.size() == k_size * k_size);
    CHECK(run.output[0][0] == -7.0f); // the sentinel survived: nothing else ran in its place
    CHECK(history.denoiser() == sr::denoise_method::none);
}

// An output in the format of the upscaler's scratch image is still an output the native members must compile for.
// A context without FSR is the one that tells: there, nothing else asks for that format.
ASYNC_INVOCABLE_TEST("sr - prewarming the front alone brings atrous up for an rgba32_float output",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary

    // Earlier tests brought both up already, and the front's init is what this pins.
    sr::reconstruct_routine::evict(ctx, sg::pixel_format::rgba32_float);
    sr::atrous_denoise_routine::evict(ctx, sg::pixel_format::rgba32_float);

    sr::reconstruct_routine::prewarm(ctx, sg::pixel_format::rgba32_float);
    (void)co_await ctx.routines.idle_completion();
    CHECK(sr::atrous_denoise_routine::try_acquire(ctx, sg::pixel_format::rgba32_float).is_ready())
        .context(cc::format("fsr supported: {}", sr::query_reconstruct_support(ctx).fsr));

    auto history = sr::reconstruct_history();
    auto const run = co_await run_once(ctx, noisy_halves(0.1f), {}, atrous_settings, 1, history);
    CHECK(run.outcome.status == sr::reconstruct_status::denoised);
}

ASYNC_INVOCABLE_TEST("sr - atrous keeps a flat image flat",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // Every weight is normalized, so averaging equal values must return that value exactly — up to float rounding.
    auto const flat = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(0.37f, 0.5f, 1.25f, 1));
    auto history = sr::reconstruct_history();
    auto const run = co_await run_once(ctx, flat, {}, atrous_settings, 1, history);
    REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
    CHECK(run.outcome.denoiser == sr::denoise_method::atrous);

    auto worst = 0.0f;
    for (auto const& p : run.output)
        worst = cc::max(worst, cc::max(tg::abs(p[0] - 0.37f), cc::max(tg::abs(p[1] - 0.5f), tg::abs(p[2] - 1.25f))));
    CHECK(worst < 1e-5f);
}

ASYNC_INVOCABLE_TEST("sr - atrous removes noise without bleeding across a guide edge",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    auto const noisy = noisy_halves(0.1f);
    auto history = sr::reconstruct_history();
    auto const run = co_await run_once(ctx, noisy, split_normals(), atrous_settings, 1, history);
    REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);

    // Well under half the input's error: a filter that did nothing, or blurred the edge away, fails this.
    auto const before = rmse_against_clean(noisy);
    auto const after = rmse_against_clean(run.output);
    CHECK(after < 0.5f * before);

    // The two columns either side of the edge are where bleeding would show: each must stay on its own side's value.
    // The normal guide is what stops the taps crossing, since the luminance difference alone is only a few noise widths.
    for (auto y = 0; y < k_size; ++y)
    {
        CHECK(tg::abs(run.output[y * k_size + k_size / 2 - 1][0] - 0.2f) < 0.1f);
        CHECK(tg::abs(run.output[y * k_size + k_size / 2][0] - 0.8f) < 0.1f);
    }
}

ASYNC_INVOCABLE_TEST("sr - atrous leaves a deep mean almost alone",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // The same pixels, claimed to average 4096 samples each: the noise a mean that deep carries is 1/64 of a single
    // sample's, so what differs between neighbours is taken for detail and kept.
    // This is what lets the denoiser sit on sv's accumulating mean without softening the converged image.
    auto const noisy = noisy_halves(0.1f);
    auto history = sr::reconstruct_history();
    auto const run = co_await run_once(ctx, noisy, {}, atrous_settings, 4096, history);
    REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);

    // Measured against the noise it would otherwise have removed: an RMS movement of a fifth of the input's own
    // deviation means detail is kept, where the one-sample test above removes well over half of it.
    auto moved_sq = 0.0f;
    for (auto i = isize(0); i < run.output.size(); ++i)
    {
        auto const d = run.output[i][0] - noisy[i][0];
        moved_sq += d * d;
    }
    auto const moved = tg::sqrt(moved_sq / f32(run.output.size()));
    CHECK(moved < 0.2f * rmse_against_clean(noisy));
}

ASYNC_INVOCABLE_TEST("sr - atrous reads a per-pixel sample count where one is given",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    // One image whose top half claims one sample a pixel and whose bottom half claims 4096, as a mean whose pixels
    // finished different numbers of paths would: the top must be filtered as a one-sample frame, the bottom left alone.
    // A scalar count of 4096 beside it must be ignored, or the top would be left alone too.
    auto const noisy = noisy_halves(0.1f);
    auto counts = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
            counts.push_back(tg::vec4f(y < k_size / 2 ? 1.0f : 4096.0f, 0, 0, 0));

    auto const color_tex = make_image(ctx);
    auto const counts_tex = make_image(ctx);
    auto const output_tex = make_image(ctx);
    auto cmd = ctx.create_command_list();
    upload(*cmd, color_tex, noisy);
    upload(*cmd, counts_tex, counts);
    auto history = sr::reconstruct_history();
    auto const outcome = sr::reconstruct_routine::execute(
        *cmd, {.color = color_tex, .output = output_tex, .sample_count = 4096, .sample_counts = counts_tex}, history,
        atrous_settings);
    auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output_tex.raw()));
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();
    REQUIRE(outcome.status == sr::reconstruct_status::denoised);
    auto const pixels = co_await readback.data();

    // The RMS movement of each half, against the input's own deviation from the clean image.
    auto const moved_in = [&](int y0, int y1)
    {
        auto sum = 0.0f;
        for (auto y = y0; y < y1; ++y)
            for (auto x = 0; x < k_size; ++x)
            {
                auto const d = pixels[y * k_size + x][0] - noisy[y * k_size + x][0];
                sum += d * d;
            }
        return tg::sqrt(sum / f32((y1 - y0) * k_size));
    };
    auto const deviation = rmse_against_clean(noisy);
    CHECK(moved_in(0, k_size / 2) > 0.5f * deviation);
    CHECK(moved_in(k_size / 2, k_size) < 0.2f * deviation);
}

namespace
{
/// A checker of 4-pixel cells, dark and light, as a reflectance.
[[nodiscard]] f32 checker_value(int x, int y)
{
    return ((x / 4 + y / 4) % 2 == 0) ? 0.2f : 0.8f;
}

/// The mean of the light cells minus the mean of the dark ones, in the red channel.
[[nodiscard]] f32 checker_contrast(cc::span<tg::vec4f const> pixels)
{
    auto light = 0.0f;
    auto dark = 0.0f;
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            if (checker_value(x, y) > 0.5f)
                light += pixels[y * k_size + x][0];
            else
                dark += pixels[y * k_size + x][0];
        }
    auto const half = f32(k_size * k_size / 2);
    return (light - dark) / half;
}
} // namespace

// A textured metal: its diffuse albedo is zero and its colour is all in the specular albedo.
// à-trous filters unsplit radiance, so it must demodulate by the sum of the two; by the diffuse half alone the round trip
// is a constant scale, and the checker is filtered as noise.
ASYNC_INVOCABLE_TEST("sr - atrous demodulates by the specular albedo too",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // Lit flat at 1, so the radiance is the reflectance.
    auto checker = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto const v = checker_value(x, y);
            checker.push_back(tg::vec4f(v, v, v, 1));
        }
    auto const black = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(0, 0, 0, 1));

    auto const color_tex = make_image(ctx);
    auto const albedo_tex = make_image(ctx);
    auto const specular_tex = make_image(ctx);
    auto const output_tex = make_image(ctx);

    auto cmd = ctx.create_command_list();
    upload(*cmd, color_tex, checker);
    upload(*cmd, albedo_tex, black);
    upload(*cmd, specular_tex, checker);

    // One sample: the edge-stop is at its widest, and a deep sample count would keep the checker whatever the guides.
    auto history = sr::reconstruct_history();
    auto const outcome
        = sr::reconstruct_routine::execute(*cmd,
                                           {
                                               .color = color_tex,
                                               .guides = {.albedo = albedo_tex, .specular_albedo = specular_tex},
                                               .output = output_tex,
                                               .sample_count = 1,
                                           },
                                           history, atrous_settings);
    auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output_tex.raw()));
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();
    auto const pixels = co_await readback.data();
    REQUIRE(outcome.status == sr::reconstruct_status::denoised);

    auto output = cc::vector<tg::vec4f>();
    for (auto i = isize(0); i < pixels.size(); ++i)
        output.push_back(pixels[i]);
    CHECK(checker_contrast(output) > 0.95f * checker_contrast(checker));
}

ASYNC_INVOCABLE_TEST("sr - denoise history restarts on first use and after a reset",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    auto const noisy = noisy_halves(0.1f);
    auto history = sr::reconstruct_history();

    auto const first = co_await run_once(ctx, noisy, {}, atrous_settings, 1, history);
    CHECK(first.outcome.restarted);
    CHECK(history.denoiser() == sr::denoise_method::atrous);
    CHECK(history.extent() == tg::vec2i(k_size, k_size));

    auto const second = co_await run_once(ctx, noisy, {}, atrous_settings, 1, history);
    CHECK(!second.outcome.restarted);

    history.reset();
    auto const after_reset = co_await run_once(ctx, noisy, {}, atrous_settings, 1, history);
    CHECK(after_reset.outcome.restarted);

    auto const again = co_await run_once(ctx, noisy, {}, atrous_settings, 1, history);
    CHECK(!again.outcome.restarted);
}

namespace
{
/// The halves with fresh noise for `frame`, as one frame of a stream of independent one-sample estimates.
[[nodiscard]] cc::vector<tg::vec4f> noisy_frame(int frame, f32 amplitude)
{
    auto pixels = clean_halves();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto& p = pixels[y * k_size + x];
            auto const v = p[0] + amplitude * noise_at(x + frame * 101, y + frame * 57);
            p = tg::vec4f(v, v, v, 1);
        }
    return pixels;
}

/// A fixed per-column value in [0.15, 0.85], the same on every run and different for every column.
///
/// High spatial frequency on purpose: a moving-stream test needs an image where following the motion actually
/// changes which value a pixel finds, and two flat halves do not — a pixel deep inside one of them has the same
/// value before and after a shift, so a reprojection that went nowhere would look identical.
[[nodiscard]] f32 clean_column(int x)
{
    auto h = u32(x + 4096) * 2654435761u;
    h ^= h >> 15;
    h *= 0x2545f491u;
    h ^= h >> 13;
    return 0.15f + 0.7f * f32(h & 0xffffu) / 65535.0f;
}

/// The column pattern translated `shift` pixels right, with fresh noise for `frame`.
[[nodiscard]] cc::vector<tg::vec4f> shifted_columns(int frame, int shift, f32 amplitude)
{
    auto pixels = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto const v = clean_column(x - shift) + amplitude * noise_at(x + frame * 101, y + frame * 57);
            pixels.push_back(tg::vec4f(v, v, v, 1));
        }
    return pixels;
}

/// The error of a shifted stream's output against the pattern it should have converged to.
///
/// The columns a shift has pulled in from off-screen are skipped: they have no history behind them yet, however
/// correct the reprojection is.
[[nodiscard]] f32 rmse_against_shifted(cc::span<tg::vec4f const> pixels, int shift)
{
    auto sum = 0.0f;
    auto count = 0;
    for (auto y = 0; y < k_size; ++y)
        for (auto x = shift; x < k_size; ++x)
        {
            auto const d = pixels[y * k_size + x][0] - clean_column(x - shift);
            sum += d * d;
            ++count;
        }
    return tg::sqrt(sum / f32(count));
}

/// A texture's worth of one value everywhere.
[[nodiscard]] cc::vector<tg::vec4f> filled(tg::vec4f v)
{
    return cc::vector<tg::vec4f>::create_filled(k_size * k_size, v);
}

/// The images one temporal stream keeps across its frames: the caller's, as sv would hold them.
struct svgf_stream
{
    sg::texture_2d color;
    sg::texture_2d normal;
    sg::texture_2d depth;
    sg::texture_2d motion;
    sg::texture_2d output;
    sr::reconstruct_history history;
};

[[nodiscard]] svgf_stream make_stream(sg::context& ctx)
{
    return {.color = make_image(ctx),
            .normal = make_image(ctx),
            .depth = make_image(ctx),
            .motion = make_image(ctx),
            .output = make_image(ctx)};
}

/// One frame of `stream`: uploads `color` with the given normals, depth and motion, denoises through the front as a
/// caller feeding fresh samples, and reads the output back.
cc::shared_async<denoise_run> stream_frame(sg::context& ctx,
                                           svgf_stream& stream,
                                           cc::span<tg::vec4f const> color,
                                           f32 depth,
                                           tg::vec2f motion = tg::vec2f(0, 0),
                                           cc::span<tg::vec4f const> normals = {})
{
    auto const own_normals = normals.empty() ? split_normals() : cc::vector<tg::vec4f>();
    auto const guide_normals = normals.empty() ? cc::span<tg::vec4f const>(own_normals) : normals;

    auto cmd = ctx.create_command_list();
    upload(*cmd, stream.color, color);
    upload(*cmd, stream.normal, guide_normals);
    upload(*cmd, stream.depth, filled(tg::vec4f(depth, 0, 0, 0)));
    upload(*cmd, stream.motion, filled(tg::vec4f(motion[0], motion[1], 0, 0)));

    auto const outcome = sr::reconstruct_routine::execute(
        *cmd,
        {.color = stream.color,
         .guides = {.normal = stream.normal, .depth = stream.depth, .motion = stream.motion},
         .output = stream.output},
        stream.history, {.denoiser = sr::denoise_method::svgf, .fresh_samples = true});
    auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(stream.output.raw()));
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();

    auto const pixels = co_await readback.data();
    auto result = denoise_run{.outcome = outcome};
    for (auto i = isize(0); i < pixels.size(); ++i)
        result.output.push_back(pixels[i]);
    co_return result;
}

[[nodiscard]] f32 max_distance_from(cc::span<tg::vec4f const> pixels, f32 value)
{
    auto worst = 0.0f;
    for (auto const& p : pixels)
        worst = cc::max(worst, tg::abs(p[0] - value));
    return worst;
}
} // namespace

namespace
{
/// Not NaN and not infinite; a sample near the float range is finite, and the extreme-sample test hands one in.
[[nodiscard]] bool finite(tg::vec4f const& p)
{
    constexpr auto largest = 3.4028234e38f;
    return tg::abs(p[0]) <= largest && tg::abs(p[1]) <= largest && tg::abs(p[2]) <= largest;
}

[[nodiscard]] int non_finite_count(cc::span<tg::vec4f const> pixels)
{
    auto count = 0;
    for (auto const& p : pixels)
        count += finite(p) ? 0 : 1;
    return count;
}

/// The noisy halves, with one pixel near the middle of the bright half set to `value`.
[[nodiscard]] cc::vector<tg::vec4f> with_one_pixel(f32 value)
{
    auto pixels = noisy_halves(0.1f);
    pixels[(k_size / 2) * k_size + 3 * k_size / 4] = tg::vec4f(value, value, value, 1);
    return pixels;
}
} // namespace

// A one-sample frame's brightest sample can be thousands of times its neighbors', and a viewer shows that frame.
// An edge-stop that takes such a sample in spreads it over the pass's whole footprint, a square that jumps to wherever
// the next frame's brightest sample lands.
// Taken in at a weight near one, a sample near the float range also overflows the pass's sum, and the next pass turns
// that infinity into NaN, a block that shows black.
// So the sample stays where it fell, and every other pixel stays near the image it sits in.
ASYNC_INVOCABLE_TEST("sr - atrous keeps a single extreme sample where it fell",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    for (auto const value : {1e6f, 1e38f})
    {
        auto history = sr::reconstruct_history();
        auto const run = co_await run_once(ctx, with_one_pixel(value), split_normals(), atrous_settings, 1, history);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        auto spread = 0;
        for (auto i = isize(0); i < run.output.size(); ++i)
            spread += finite(run.output[i]) && run.output[i][0] > 8.0f ? 1 : 0;
        CHECK(non_finite_count(run.output) == 0).dump("value", value);
        // The sample's own pixel keeps it; ten times the image's brightest elsewhere is the sample spread.
        CHECK(spread <= 1).dump("value", value).dump("pixels past ten times the image", spread);
    }
}

// A half-float target holds nothing past 65504, so a bright enough sample arrives as infinity, and a NaN is one bad
// division away: one such pixel must not take its neighbors with it, on its own frame or on any after it.
ASYNC_INVOCABLE_TEST("sr - a non-finite pixel spreads through neither atrous nor svgf, on any frame",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto const inf = 1.0f / tg::abs(noise_at(0, 0) * 0.0f);
    auto const nan = inf * 0.0f;
    for (auto const bad : {inf, nan})
    {
        auto history = sr::reconstruct_history();
        auto const run = co_await run_once(ctx, with_one_pixel(bad), split_normals(), atrous_settings, 1, history);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        CHECK(non_finite_count(run.output) == 0).dump("atrous, input", bad);

        // SVGF keeps a history, so a bad pixel on one frame could poison every frame after it.
        auto stream = make_stream(ctx);
        for (auto frame = 0; frame < 6; ++frame)
        {
            auto color = noisy_frame(frame, 0.1f);
            if (frame == 1)
                color[(k_size / 2) * k_size + 3 * k_size / 4] = tg::vec4f(bad, bad, bad, 1);
            auto const s = co_await stream_frame(ctx, stream, color, 1.0f);
            REQUIRE(s.outcome.status == sr::reconstruct_status::denoised);
            CHECK(non_finite_count(s.output) == 0).dump("svgf, input", bad).dump("frame", frame);
        }
    }
}

namespace
{
/// The halves as a mean of `n` samples, each with noise of `amplitude`, and in alpha the mean of each sample's luminance
/// squared, as an integrator accumulating a moment writes them.
[[nodiscard]] cc::vector<tg::vec4f> measured_halves(int n, f32 amplitude)
{
    auto pixels = cc::vector<tg::vec4f>();
    for (auto y = 0; y < k_size; ++y)
        for (auto x = 0; x < k_size; ++x)
        {
            auto mean = 0.0f;
            auto moment = 0.0f;
            for (auto i = 0; i < n; ++i)
            {
                auto const v = clean_value(x) + amplitude * noise_at(x + 131 * i, y + 71 * i);
                mean += v;
                moment += v * v; // a gray sample's luminance is its value
            }
            pixels.push_back(tg::vec4f(mean / f32(n), mean / f32(n), mean / f32(n), moment / f32(n)));
        }
    return pixels;
}

/// `run_once` for a color whose alpha carries its moment, `reconstruct_inputs::moment_in_alpha`.
cc::shared_async<denoise_run> run_measured(sg::context& ctx,
                                           cc::span<tg::vec4f const> color,
                                           u32 sample_count,
                                           sr::reconstruct_history& history)
{
    auto const color_tex = make_image(ctx);
    auto const output_tex = make_image(ctx);
    auto const normal_tex = make_image(ctx);
    auto cmd = ctx.create_command_list();
    upload(*cmd, color_tex, color);
    upload(*cmd, normal_tex, split_normals());
    auto const outcome = sr::reconstruct_routine::execute(*cmd,
                                                          {.color = color_tex,
                                                           .guides = {.normal = normal_tex},
                                                           .output = output_tex,
                                                           .sample_count = sample_count,
                                                           .moment_in_alpha = true},
                                                          history, atrous_settings);
    auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output_tex.raw()));
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();
    auto const pixels = co_await readback.data();
    auto result = denoise_run{.outcome = outcome};
    for (auto i = isize(0); i < pixels.size(); ++i)
        result.output.push_back(pixels[i]);
    co_return result;
}
} // namespace

// With each pixel's variance measured from its moment, à-trous removes a young mean's noise and leaves a converged one alone,
// whose measured noise is too small to average anything across.
ASYNC_INVOCABLE_TEST("sr - atrous steered by a measured variance denoises a young mean and leaves a converged one",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto young_history = sr::reconstruct_history();
    auto const young = measured_halves(8, 0.3f);
    auto const young_run = co_await run_measured(ctx, young, 8, young_history);
    REQUIRE(young_run.outcome.status == sr::reconstruct_status::denoised);
    CHECK(rmse_against_clean(young_run.output) < 0.5f * rmse_against_clean(young))
        .dump("raw", rmse_against_clean(young))
        .dump("denoised", rmse_against_clean(young_run.output));
    // The moment comes back untouched in alpha.
    CHECK(young_run.output[100][3] == young[100][3]);

    // A deep mean of a two-valued image: its measured noise is a tiny fraction of the step, which stays where it is.
    auto converged_history = sr::reconstruct_history();
    auto const converged = measured_halves(1024, 0.3f);
    auto const converged_run = co_await run_measured(ctx, converged, 1024, converged_history);
    REQUIRE(converged_run.outcome.status == sr::reconstruct_status::denoised);
    auto moved = 0.0f;
    for (auto i = isize(0); i < converged.size(); ++i)
        moved = cc::max(moved, tg::abs(converged_run.output[i][0] - converged[i][0]));
    CHECK(moved < 0.05f).dump("largest change", moved);
}

// One extreme sample in a mean of sixteen: its measured variance is huge, and a window steered by it would take it in
// everywhere around it; capped against the neighborhood's median, it stays where it fell.
ASYNC_INVOCABLE_TEST("sr - atrous steered by a measured variance keeps a single extreme sample where it fell",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    (void)sr_test::shader_fixtures();
    co_await prewarm(ctx);

    auto image = measured_halves(16, 0.1f);
    auto const at = (k_size / 2) * k_size + 3 * k_size / 4;
    // One of the sixteen samples was 1e4: the mean and the moment both carry it.
    auto const extreme = 1e4f;
    auto const mean = image[at][0] + extreme / 16.0f;
    image[at] = tg::vec4f(mean, mean, mean, image[at][3] + extreme * extreme / 16.0f);
    auto history = sr::reconstruct_history();
    auto const run = co_await run_measured(ctx, image, 16, history);
    REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
    auto spread = 0;
    for (auto i = isize(0); i < run.output.size(); ++i)
        spread += i != at && run.output[i][0] > 2.0f ? 1 : 0;
    CHECK(spread == 0).dump("pixels lifted past twice the image", spread);
}

// A viewer's denoised image is a half float, which holds nothing past 65504, and a lamp in the image is brighter than that.
// Converted as it was, such a pixel became infinity, which whatever reads the image next turns into NaN.
ASYNC_INVOCABLE_TEST("sr - atrous and svgf saturate a pixel past a half float's range in a half-float output",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;
    (void)sr_test::shader_fixtures();
    sr::atrous_denoise_routine::prewarm(ctx, sg::pixel_format::rgba16_float);
    sr::svgf_denoise_routine::prewarm(ctx, sg::pixel_format::rgba16_float);
    sr::reconstruct_routine::prewarm(ctx, sg::pixel_format::rgba16_float);
    (void)co_await ctx.routines.idle_completion();

    for (auto const member : {sr::denoise_method::atrous, sr::denoise_method::svgf})
    {
        auto stream = make_stream(ctx);
        stream.output = ctx.persistent.create_texture_2d(
            {.format = sg::pixel_format::rgba16_float, .width = k_size, .height = k_size, .usage = image_usage});
        auto shown = cc::vector<tg::vec4f>();
        // A few frames, so SVGF's history holds the bright image too.
        for (auto frame = 0; frame < 3; ++frame)
        {
            auto cmd = ctx.create_command_list();
            upload(*cmd, stream.color, filled(tg::vec4f(1e6f, 1e6f, 1e6f, 1)));
            upload(*cmd, stream.normal, split_normals());
            upload(*cmd, stream.depth, filled(tg::vec4f(1, 0, 0, 0)));
            upload(*cmd, stream.motion, filled(tg::vec4f(0, 0, 0, 0)));
            auto const outcome = sr::reconstruct_routine::execute(
                *cmd,
                {.color = stream.color,
                 .guides = {.normal = stream.normal, .depth = stream.depth, .motion = stream.motion},
                 .output = stream.output},
                stream.history, {.denoiser = member, .fresh_samples = member == sr::denoise_method::svgf});
            auto const readback = cmd->download.bytes_from_texture(stream.output.raw());
            ctx.submit_command_list(cc::move(cmd));
            ctx.advance_epoch();
            REQUIRE(outcome.status == sr::reconstruct_status::denoised).dump("member", sr::to_string(member));
            shown = sr_test::unpacked(sg::pixel_format::rgba16_float, co_await readback.bytes(), k_size * k_size);
        }
        auto saturated = 0;
        for (auto const& p : shown)
            saturated += p[0] == 65504.0f && p[1] == 65504.0f && p[2] == 65504.0f ? 1 : 0;
        CHECK(saturated == k_size * k_size).dump("member", sr::to_string(member)).dump("saturated pixels", saturated);
    }
}

ASYNC_INVOCABLE_TEST("sr - svgf converges a static noisy stream",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // Eight independent one-sample frames of a still image.
    // Each frame's noise is fresh, so the history averages it away: the error has to fall as the stream goes on, well
    // below what one frame alone gets to.
    auto stream = make_stream(ctx);
    auto first_error = 0.0f;
    auto last_error = 0.0f;
    for (auto frame = 0; frame < 8; ++frame)
    {
        auto const run = co_await stream_frame(ctx, stream, noisy_frame(frame, 0.1f), 1.0f);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        CHECK(run.outcome.denoiser == sr::denoise_method::svgf);
        CHECK(run.outcome.restarted == (frame == 0));
        if (frame == 0)
            first_error = rmse_against_clean(run.output);
        last_error = rmse_against_clean(run.output);
    }

    CHECK(last_error < 0.6f * first_error);
    CHECK(last_error < 0.25f * rmse_against_clean(noisy_frame(0, 0.1f)));
}

ASYNC_INVOCABLE_TEST("sr - svgf follows a moving image through its motion vectors",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // A high-frequency column pattern translated one pixel right per frame, with a motion vector saying exactly that.
    // A motion vector is this frame's pixel minus last frame's, so a surface that moved +1 in x carries (1, 0).
    //
    // The normals and the depth are flat everywhere, so the temporal pass's surface test accepts every reprojection
    // and the ONLY thing separating the two runs below is which texel each pixel reads its history from.
    //
    // This is what a stream of zero motion cannot pin: with every pixel reading from its own position, a flipped
    // sign, a missing half-pixel offset or a mis-wired motion binding all still converge.
    auto const flat_normals = filled(tg::vec4f(0, 0, 1, 0));

    auto with_motion = make_stream(ctx);
    auto with_motion_last = 0.0f;
    for (auto frame = 0; frame < 8; ++frame)
    {
        auto const run = co_await stream_frame(ctx, with_motion, shifted_columns(frame, frame, 0.1f), 1.0f,
                                               tg::vec2f(1, 0), flat_normals);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        CHECK(run.outcome.restarted == (frame == 0));
        with_motion_last = rmse_against_shifted(run.output, frame);
    }

    // The same stream told nothing moved: each pixel then blends the history of the column that used to be under it,
    // which is a different column's value, and the result is an average across the pattern rather than a mean of it.
    auto without_motion = make_stream(ctx);
    auto without_motion_last = 0.0f;
    for (auto frame = 0; frame < 8; ++frame)
    {
        auto const run = co_await stream_frame(ctx, without_motion, shifted_columns(frame, frame, 0.1f), 1.0f,
                                               tg::vec2f(0, 0), flat_normals);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        without_motion_last = rmse_against_shifted(run.output, frame);
    }

    // Following the motion is the whole mechanism, so it must converge substantially further.
    //
    // 0.6 rather than something tighter: the defects this exists to catch — a flipped sign, a missing half-pixel
    // offset, a motion texture bound to the wrong slot — do not shave the ratio, they remove reprojection, so the
    // result collapses toward the told-nothing-moved figure.
    // Anything between the two values catches all three, and the slack is what keeps a float-rounding difference
    // between two backends or two drivers from failing a test that is measuring a factor of two.
    CHECK(with_motion_last < 0.6f * without_motion_last);

    // And it must reach the same place a stream that never moved does: that is what reprojection buys.
    auto still = make_stream(ctx);
    auto still_last = 0.0f;
    for (auto frame = 0; frame < 8; ++frame)
    {
        auto const run
            = co_await stream_frame(ctx, still, shifted_columns(frame, 0, 0.1f), 1.0f, tg::vec2f(0, 0), flat_normals);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        still_last = rmse_against_shifted(run.output, 0);
    }
    CHECK(with_motion_last < 2.0f * still_last);
}

ASYNC_INVOCABLE_TEST("sr - svgf drops the history where the depth jumped, and after a reset",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // A few frames of one flat value build a history of it.
    auto stream = make_stream(ctx);
    for (auto frame = 0; frame < 4; ++frame)
        (void)co_await stream_frame(ctx, stream, filled(tg::vec4f(0.2f, 0.2f, 0.2f, 1)), 1.0f);

    // The depth doubles everywhere with no motion: a different surface now sits behind every pixel, and blending the
    // old value in would ghost it.
    // Every pixel must show only the new value, rather than a blend weighted toward the history.
    auto const jumped = co_await stream_frame(ctx, stream, filled(tg::vec4f(0.8f, 0.8f, 0.8f, 1)), 2.0f);
    REQUIRE(jumped.outcome.status == sr::reconstruct_status::denoised);
    CHECK(max_distance_from(jumped.output, 0.8f) < 1e-3f);

    // A reset is the caller saying the same thing — a camera cut — where the geometry does not show it.
    for (auto frame = 0; frame < 4; ++frame)
        (void)co_await stream_frame(ctx, stream, filled(tg::vec4f(0.8f, 0.8f, 0.8f, 1)), 2.0f);
    stream.history.reset();
    auto const after_reset = co_await stream_frame(ctx, stream, filled(tg::vec4f(0.3f, 0.3f, 0.3f, 1)), 2.0f);
    CHECK(after_reset.outcome.restarted);
    CHECK(max_distance_from(after_reset.output, 0.3f) < 1e-3f);
}

ASYNC_INVOCABLE_TEST("sr - a denoised image keeps the alpha it came in with",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    // `reconstruct_inputs::output` promises rgb is the denoised radiance and alpha is `color`'s, carried through.
    // Every other test here feeds alpha 1 and reads only channel 0, so a member writing a constant — or leaking its
    // own per-pass value — would pass all of them.
    auto const noisy = with_marker_alpha(noisy_halves(0.1f));

    // a-trous at `fast`: three passes, so both scratch images are used and the alpha is copied through each of them
    // rather than only surviving a single-pass shortcut.
    auto atrous_history = sr::reconstruct_history();
    auto const atrous_run = co_await run_once(
        ctx, noisy, {}, {.denoiser = sr::denoise_method::atrous, .quality = sr::denoise_quality::fast}, 1,
        atrous_history);
    REQUIRE(atrous_run.outcome.status == sr::reconstruct_status::denoised);
    CHECK(worst_alpha_drift(atrous_run.output) == 0.0f);

    // SVGF carries a per-pixel variance in alpha between its own passes and swaps the caller's back only on the last
    // one, so it is the fragile half.
    // Checked on a later frame, where a history exists and the earlier passes really did write variance there.
    auto stream = make_stream(ctx);
    auto svgf_alpha_drift = -1.0f;
    for (auto frame = 0; frame < 3; ++frame)
    {
        auto const run = co_await stream_frame(ctx, stream, with_marker_alpha(noisy_frame(frame, 0.1f)), 1.0f);
        REQUIRE(run.outcome.status == sr::reconstruct_status::denoised);
        svgf_alpha_drift = worst_alpha_drift(run.output);
    }
    CHECK(svgf_alpha_drift == 0.0f);

    // OIDN writes its result from the network's tensor, which holds no alpha, so it reads the caller's back.
    if (sr::query_reconstruct_support(ctx).oidn)
    {
        auto oidn_history = sr::reconstruct_history();
        auto const oidn_run = co_await run_once_with_albedo(ctx, noisy, split_normals(),
                                                            {.denoiser = sr::denoise_method::oidn}, oidn_history);
        REQUIRE(oidn_run.outcome.status == sr::reconstruct_status::denoised);
        CHECK(worst_alpha_drift(oidn_run.output) == 0.0f);
    }
}

ASYNC_INVOCABLE_TEST("sr - denoise refuses svgf without a motion guide",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    (void)sr_test::shader_fixtures(); // sr's one library, alive for the whole binary
    co_await prewarm(ctx);

    nx::allow_warnings("denoiser 'svgf' did not run");

    // A required guide that is missing is refused at the front, before the member would assert on it.
    auto history = sr::reconstruct_history();
    auto const run = co_await run_once(ctx, noisy_halves(0.1f), split_normals(),
                                       {.denoiser = sr::denoise_method::svgf, .fresh_samples = true}, 1, history);
    CHECK(run.outcome.status == sr::reconstruct_status::unsupported);
    CHECK(run.outcome.denoiser == sr::denoise_method::svgf);
    CHECK(run.output[0][0] == -7.0f);
}

// DLSS Ray Reconstruction, where it can run at all.
//
// A vendor member's test is gated on its hardware and SKIPs elsewhere rather than passing, because a green result on a
// machine that cannot run it says nothing — see the `dlss_rr` paragraph in libs/graphics/shaped-rendering/docs/reconstruction.md.
// So this runs on an RTX adapter with the SDK fetched, and reports "not run" on everything else.
//
// What it pins is the contract the front depends on, not the picture: a call carrying every required guide denoises,
// and one missing a required guide refuses rather than running degraded.
// The image itself is the driver's and changes with it, which is why no reference is committed.
//
// Holds sg-reload-generation: a reload another test signals makes the routine pending until the next tick, and the
// calls below assume it stays ready from the prewarm to the last of them.
ASYNC_INVOCABLE_TEST("sr - dlss ray reconstruction denoises, and refuses a call without its guides",
                     (sg::context_handle const& ctx_h),
                     exclusive("slib-shader-library"),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    if (!sr::query_reconstruct_support(ctx).dlss_rr)
        SKIP("no DLSS Ray Reconstruction here — the SDK is fetched on request, and it needs an RTX adapter on dx12");

    // The member opens NGX in its init, so it is a routine that has to be ticked up like any other before its first
    // call — `try_acquire` reports readiness rather than establishing it.
    co_await prewarm(ctx);

    // A reload runs the init again on the same routine, and it must not open NGX a second time.
    // An open no close balances keeps NGX open for the device until exit, where its library releases the device
    // after the driver's threads are gone, and the process never exits.
    // The count is the device's, and every context on this adapter shares one D3D12 device, so it is compared, not fixed.
    auto const opens = sr::impl::dlss_open_count(ctx);
    REQUIRE(opens >= 1);
    sg::signal_reload();
    co_await prewarm(ctx);
    CHECK(sr::impl::dlss_open_count(ctx) == opens);

    // Every guide it requires, all at the input extent.
    // The values are a plausible surface rather than a rendered one: what is under test is that NGX accepts the set
    // and writes the output, and a network's opinion of a synthetic image is not something to assert on.
    auto const color = make_image(ctx);
    auto const albedo = make_image(ctx);
    auto const specular_albedo = make_image(ctx);
    auto const normal = make_image(ctx);
    auto const roughness = make_image(ctx);
    auto const depth = make_image(ctx);
    auto const motion = make_image(ctx);
    auto const output = make_image(ctx);

    auto const flat = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(0.5f, 0.5f, 0.5f, 1));
    auto const zero = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(0, 0, 0, 0));
    auto const ones = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(1, 1, 1, 1));
    auto const sentinel = cc::vector<tg::vec4f>::create_filled(k_size * k_size, tg::vec4f(-7, -7, -7, -7));

    auto const guides = sr::reconstruct_guides{.albedo = albedo,
                                               .specular_albedo = specular_albedo,
                                               .normal = normal,
                                               .roughness = roughness,
                                               .depth = depth,
                                               .motion = motion};

    {
        auto cmd = ctx.create_command_list();
        upload(*cmd, color, noisy_halves(0.5f));
        upload(*cmd, albedo, flat);
        upload(*cmd, specular_albedo, zero);
        upload(*cmd, normal, ones);
        upload(*cmd, roughness, ones);
        upload(*cmd, depth, ones);
        upload(*cmd, motion, zero);
        upload(*cmd, output, sentinel);

        auto history = sr::reconstruct_history();
        auto const out
            = sr::dlss_rr_routine::execute(*cmd, {.color = color, .guides = guides, .output = output}, history);
        ctx.submit_command_list(cc::move(cmd));
        ctx.advance_epoch();

        CHECK(out.denoiser == sr::denoise_method::dlss_rr);
        CHECK(out.status == sr::reconstruct_status::denoised).context(cc::format("status {}", int(out.status)));

        // The first call of a stream starts from no history, which is what tells a caller its result is the weakest
        // one the stream will produce.
        CHECK(out.restarted);

        // What this block checks is that the feature is rebuilt when the output extent moves.
        // A feature is built for a PAIR of extents, so an output that moves while the input stays put is a rebuild.
        // Reachable rather than theoretical: the input is the output divided by a preset ratio and rounded, so more
        // than one output extent maps to the same traced size — a window dragged one pixel does it at 1.5.
        // Without the output extent in the history's identity this call reuses a feature whose InTargetWidth is stale.
        CHECK(history.extent() == tg::vec2i(k_size, k_size));
        CHECK(history.output_extent() == tg::vec2i(k_size, k_size));

        auto const wider = ctx.persistent.create_texture_2d(
            {.format = sg::pixel_format::rgba32_float, .width = k_size * 2, .height = k_size * 2, .usage = image_usage});
        // Nothing is awaited since the first call, so the frame that evaluated the old feature may still be on the GPU
        // when this call drops it.
        auto const old = sr::impl::dlss_stream_of(history);
        auto const old_released = sr::impl::dlss_released_flag(history);
        REQUIRE(old != nullptr);
        auto cmd2 = ctx.create_command_list();
        auto const upscaled
            = sr::dlss_rr_routine::execute(*cmd2, {.color = color, .guides = guides, .output = wider}, history);

        // The drop happened inside that execute, and a stream goes back to the cache only once its epoch retired.
        // Checked here and nowhere later: once the GPU may have finished, "not yet back" is a race.
        CHECK((!sr::impl::dlss_is_cached(ctx, old) && !old_released->load()))
            .context("a dropped stream waits for the epoch it was dropped in");
        ctx.submit_command_list(cc::move(cmd2));
        ctx.advance_epoch();

        CHECK(upscaled.restarted).context("the output extent moved, so the feature is rebuilt");
        CHECK(history.output_extent() == tg::vec2i(k_size * 2, k_size * 2));
        (void)co_await ctx.idle_completion();
        ctx.advance_epoch();
        (void)co_await ctx.idle_completion();
        // back in the cache, or released from it where streams other tests handed back meanwhile filled it
        CHECK((sr::impl::dlss_is_cached(ctx, old) || old_released->load())).context("the dropped stream is handed back");

        // `quality` is fixed at creation like the extents, so a new one is a new stream rather than a no-op.
        auto cmd3 = ctx.create_command_list();
        auto const requalified = sr::dlss_rr_routine::execute(
            *cmd3, {.color = color, .guides = guides, .output = wider}, history, {.quality = sr::denoise_quality::best});
        ctx.submit_command_list(cc::move(cmd3));
        ctx.advance_epoch();

        CHECK(requalified.status == sr::reconstruct_status::denoised);
        CHECK(requalified.restarted).context("the quality changed, so the stream is rebuilt");
        (void)co_await ctx.idle_completion();
    }

    // A call without the specular guides is refused, not run degraded: NGX reads every one of them, and a member that
    // quietly dropped to a subset would be a different denoiser wearing this one's name.
    {
        auto cmd = ctx.create_command_list();
        upload(*cmd, output, sentinel);

        auto thin = guides;
        thin.specular_albedo = {};
        thin.roughness = {};

        auto history = sr::reconstruct_history();
        auto const out = sr::dlss_rr_routine::execute(*cmd, {.color = color, .guides = thin, .output = output}, history);
        auto const readback = sg::data_future<tg::vec4f>(cmd->download.bytes_from_texture(output.raw()));
        ctx.submit_command_list(cc::move(cmd));
        ctx.advance_epoch();

        CHECK(out.status == sr::reconstruct_status::unsupported);

        // And it wrote nothing, which is what lets a caller composite the raw image instead.
        auto const pixels = co_await readback.data();
        REQUIRE(pixels.size() == k_size * k_size);
        CHECK(pixels[0][0] == -7.0f);
    }
}

// A history may outlive the routine its stream was created by, and the routine's last close shuts NGX down.
// The close must release that stream's feature first: one still alive at `Shutdown1` keeps NGX's reference to the
// device, which NGX's library drops at process exit under the loader lock, and the process never exits.
// The history dropped after the close then calls nothing of NGX's.
ASYNC_INVOCABLE_TEST("sr - a dlss history outliving its routine is released by the routine's last close, before NGX "
                     "shuts down",
                     (sg::context_handle const& ctx_h),
                     exclusive("slib-shader-library"),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    if (!sr::query_reconstruct_support(ctx).dlss_rr)
        SKIP("no DLSS Ray Reconstruction here — the SDK is fetched on request, and it needs an RTX adapter on dx12");
    co_await prewarm(ctx);

    auto const image = [&] { return make_image(ctx); };
    auto const color = image();
    auto const output = image();
    auto const guides = sr::reconstruct_guides{.albedo = image(),
                                               .specular_albedo = image(),
                                               .normal = image(),
                                               .roughness = image(),
                                               .depth = image(),
                                               .motion = image()};
    {
        auto history = sr::reconstruct_history();
        auto cmd = ctx.create_command_list();
        upload(*cmd, color, noisy_halves(0.5f));
        auto const out
            = sr::dlss_rr_routine::execute(*cmd, {.color = color, .guides = guides, .output = output}, history);
        ctx.submit_command_list(cc::move(cmd));
        ctx.advance_epoch();
        REQUIRE(out.status == sr::reconstruct_status::denoised);
        auto const released = sr::impl::dlss_released_flag(history);
        REQUIRE(released != nullptr);

        // The routine's close waits for the epoch it was evicted in to retire.
        sr::dlss_rr_routine::evict(ctx);
        ctx.advance_epoch();
        (void)co_await ctx.idle_completion();
        ctx.advance_epoch();
        (void)co_await ctx.idle_completion();

        // Every context on this adapter shares one D3D12 device, so another may still hold NGX open, and then nothing shut down.
        if (sr::impl::dlss_open_count(ctx) == 0)
            CHECK(released->load()).context("the last close released the feature a history still held");
    }
    (void)co_await ctx.idle_completion();

    // the routine back for the tests after this one
    co_await prewarm(ctx);
}

// Making a feature costs the recording thread 30 to 90 ms and taking one from the cache under a millisecond,
// so a feature handed back is cached for its size and the next history of that size takes it,
// and `prepare` makes one ahead into the cache the same way.
ASYNC_INVOCABLE_TEST("sr - a dlss history takes a cached feature of its size instead of making one, and prepare makes "
                     "one ahead",
                     (sg::context_handle const& ctx_h),
                     exclusive("slib-shader-library"),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    sg::context& ctx = *ctx_h;

    if (!sr::query_reconstruct_support(ctx).dlss_rr)
        SKIP("no DLSS Ray Reconstruction here — the SDK is fetched on request, and it needs an RTX adapter on dx12");
    co_await prewarm(ctx);

    // Every context on this adapter shares one D3D12 device, and so one NGX instance and its cache, which other tests use too:
    // each run of this test draws at a size of its own, which no other test makes a feature for.
    static auto runs = cc::atomic<int>(0);
    auto const own = tg::vec2i(k_size - 1 - runs.fetch_add(1), k_size - 1);
    auto const image_of = [&](tg::vec2i extent)
    {
        return ctx.persistent.create_texture_2d(
            {.format = sg::pixel_format::rgba32_float, .width = extent[0], .height = extent[1], .usage = image_usage});
    };
    auto const color = image_of(own);
    auto const output = make_image(ctx);
    auto const guides = sr::reconstruct_guides{.albedo = image_of(own),
                                               .specular_albedo = image_of(own),
                                               .normal = image_of(own),
                                               .roughness = image_of(own),
                                               .depth = image_of(own),
                                               .motion = image_of(own)};
    auto const run = [&](sr::reconstruct_history& history, sr::dlss_options const& options)
    {
        auto cmd = ctx.create_command_list();
        auto const out
            = sr::dlss_rr_routine::execute(*cmd, {.color = color, .guides = guides, .output = output}, history, options);
        ctx.submit_command_list(cc::move(cmd));
        ctx.advance_epoch();
        return out;
    };

    auto first = sr::reconstruct_history();
    REQUIRE(run(first, {}).status == sr::reconstruct_status::denoised);
    auto const first_stream = sr::impl::dlss_stream_of(first);
    REQUIRE(first_stream != nullptr);
    // another quality hands the feature back, which reaches the cache once its epoch retired
    REQUIRE(run(first, {.quality = sr::denoise_quality::fast}).status == sr::reconstruct_status::denoised);
    auto const fast_stream = sr::impl::dlss_stream_of(first);
    (void)co_await ctx.idle_completion();
    ctx.advance_epoch();
    (void)co_await ctx.idle_completion();
    CHECK(sr::impl::dlss_is_cached(ctx, first_stream));
    {
        auto const out = run(first, {});
        CHECK(out.status == sr::reconstruct_status::denoised);
        CHECK(out.restarted).context("a stream taken back starts from no history");
        CHECK(sr::impl::dlss_stream_of(first) == first_stream).context("a history takes back the feature it used itself");
    }
    (void)co_await ctx.idle_completion();
    ctx.advance_epoch();
    (void)co_await ctx.idle_completion();
    {
        // A reset leaves something of a feature's last stream, so another history gets one no evaluation ran on.
        auto second = sr::reconstruct_history();
        CHECK(run(second, {.quality = sr::denoise_quality::fast}).status == sr::reconstruct_status::denoised);
        CHECK(sr::impl::dlss_stream_of(second) != fast_stream).context("another history never takes a feature the first used");
    }
    (void)co_await ctx.idle_completion();
    ctx.advance_epoch();
    (void)co_await ctx.idle_completion();

    // another quality, so a size no feature was made for yet
    auto const best = sr::dlss_feature_size{.input_extent = own,
                                            .output_extent = tg::vec2i(k_size, k_size),
                                            .quality = sr::denoise_quality::best};
    CHECK(sr::impl::dlss_cached_stream(ctx, best) == nullptr);
    co_await cc::async_settled(sr::dlss_rr_routine::prepare(ctx, cc::span<sr::dlss_feature_size const>(&best, 1)));
    auto const prepared = sr::impl::dlss_cached_stream(ctx, best);
    CHECK(prepared != nullptr).context("prepare made the size into the cache");
    {
        auto third = sr::reconstruct_history();
        CHECK(run(third, {.quality = sr::denoise_quality::best}).status == sr::reconstruct_status::denoised);
        CHECK(sr::impl::dlss_stream_of(third) == prepared).context("the history takes the feature prepare made");
    }
    (void)co_await ctx.idle_completion();

    // More sizes than the cache keeps: what is made past its capacity is released.
    auto many = cc::vector<sr::dlss_feature_size>();
    for (auto i = 1; i <= 10; ++i)
        many.push_back({.input_extent = own - tg::vec2i(i, 0), .output_extent = tg::vec2i(k_size, k_size)});
    co_await cc::async_settled(sr::dlss_rr_routine::prepare(ctx, many));
    CHECK(sr::impl::dlss_cached_count(ctx) <= 8).context("the cache keeps 8 at most");
}

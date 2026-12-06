#include "shader_fixtures.hh"
#include "texel_formats.hh"

#include <clean-core/thread/async_coroutine.hh>
#include <nexus/async-test.hh>
#include <nexus/test.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/flip_routine.hh>
#include <typed-geometry/scalar/scalar.hh>

using namespace cc::primitive_defines;

// sr::flip_routine: LDR-FLIP, held to NVIDIA's reference implementation.
//
// The two images are drawn here and in flip_reference.py alike, which prints the reference's mean and the error of a few pixels;
// a pixel each where the images differ in color, in an edge moved, in noise, in a pattern flattened, and where they agree.

namespace
{
constexpr auto width = 96;
constexpr auto height = 64;

/// flip_reference.py's hash, in 32-bit unsigned arithmetic.
u32 hashed(int x, int y, int c)
{
    return (u32(x) * 73856093u) ^ (u32(y) * 19349663u) ^ (u32(c) * 83492791u);
}

/// The gradient behind both images.
int gradient(int x, int y, int c)
{
    return c == 0 ? x * 255 / 95 : c == 1 ? y * 255 / 63 : (x + y) * 255 / 158;
}

/// A gradient, a red square and a checkerboard, as display bytes.
int reference_byte(int x, int y, int c)
{
    if (x >= 64)
        return (x / 4 + y / 4) % 2 == 0 ? 200 : 30;
    if (x >= 20 && x < 36 && y >= 10 && y < 26)
        return c == 0 ? 230 : 40;
    return gradient(x, y, c);
}

/// The reference greened on the left, its square moved two texels, noise below, and the checkerboard's right half flattened.
int test_byte(int x, int y, int c)
{
    if (x >= 80)
        return 115;
    if (x >= 22 && x < 38 && y >= 10 && y < 26)
        return c == 0 ? 230 : 40;
    if (x >= 20 && x < 22 && y >= 10 && y < 26)
        return gradient(x, y, c);
    auto v = reference_byte(x, y, c);
    if (x < 16 && c == 1)
        v += 25;
    if (y >= 40 && x >= 40 && x < 60)
        v += int(hashed(x, y, c) % 41u) - 20;
    return cc::clamp(v, 0, 255);
}

/// An image of `bytes` as display values in a float texture, sRGB-encoded, or decoded where `linear`.
template <class F>
sg::texture_2d image_of(sg::context& ctx, F bytes, bool linear)
{
    auto const decode = [](f32 c) { return c <= 0.04045f ? c / 12.92f : tg::pow((c + 0.055f) / 1.055f, 2.4f); };
    auto texels = cc::vector<tg::vec4f>();
    for (auto y = 0; y < height; ++y)
        for (auto x = 0; x < width; ++x)
        {
            auto t = tg::vec4f(1, 1, 1, 1);
            for (auto c = 0; c < 3; ++c)
                t[c] = linear ? decode(f32(bytes(x, y, c)) / 255.f) : f32(bytes(x, y, c)) / 255.f;
            texels.push_back(t);
        }
    auto const image
        = ctx.persistent.create_texture_2d({.format = sg::pixel_format::rgba32_float,
                                            .width = width,
                                            .height = height,
                                            .usage = sg::texture_usage::texture | sg::texture_usage::copy_dst});
    ctx.upload.bytes_to_texture(image.raw(),
                                cc::make_pinned_data(sr_test::packed(sg::pixel_format::rgba32_float, texels)));
    return image;
}

struct compared
{
    f64 mean = 0.0;
    cc::vector<f32> error;
};

/// FLIP of `test` against `reference` on `ctx`: its mean and each pixel's error, read back.
cc::shared_async<compared> flip_of(sg::context& ctx, sg::texture_2d reference, sg::texture_2d test, bool encoded)
{
    sr::flip_routine::prewarm(ctx);
    (void)co_await ctx.routines.idle_completion();
    auto cmd = ctx.create_command_list();
    auto const result = sr::flip_routine::execute(*cmd, {.reference = reference, .test = test, .encoded = encoded});
    REQUIRE(result.has_value()); // prewarmed above, so none here is a compile failure rather than a race
    auto const sums = cmd->download.data_from_buffer(result.value().row_sums);
    auto const error = cmd->download.bytes_from_texture(result.value().error.raw());
    ctx.submit_command_list(cc::move(cmd));
    ctx.advance_epoch();
    auto const landing_sums = sums.data();
    auto const& row_sums = co_await landing_sums;
    auto const landing_error = error.bytes();
    auto const& bytes = co_await landing_error;
    auto out
        = compared{.mean = sr::flip_routine::mean(cc::span<f32 const>(row_sums.data(), row_sums.size()), width * height)};
    auto const* const floats = reinterpret_cast<f32 const*>(bytes.span().data());
    out.error = cc::vector<f32>::create_copy_of(cc::span<f32 const>(floats, bytes.span().size() / isize(sizeof(f32))));
    co_return out;
}
} // namespace

ASYNC_INVOCABLE_TEST("sr - FLIP measures what NVIDIA's reference measures, pixel by pixel and on the mean",
                     (sg::context_handle const& ctx_h),
                     exclusive("sg-reload-generation"))
{
    REQUIRE(ctx_h != nullptr);
    auto& ctx = *ctx_h;
    (void)sr_test::shader_fixtures();

    auto const reference = image_of(ctx, reference_byte, false);
    auto const test = image_of(ctx, test_byte, false);
    auto const flip = co_await flip_of(ctx, reference, test, true);
    REQUIRE(flip.error.size() == width * height);

    // flip_reference.py's output, flip-evaluator 1.7
    constexpr auto reference_mean = 0.1973501;
    struct pixel
    {
        int x;
        int y;
        f32 error;
    };
    constexpr pixel expected[] = {
        {2, 2, 0.3237654f},   {10, 30, 0.5036842f}, {21, 15, 0.7046764f}, {30, 18, 0.0782492f},
        {37, 20, 0.6576533f}, {45, 50, 0.1974065f}, {55, 45, 0.1208555f}, {70, 10, 0.0000000f},
        {79, 33, 0.5137494f}, {85, 20, 0.4991462f}, {90, 60, 0.2424548f}, {63, 5, 0.0000000f},
    };
    CHECK(tg::abs(flip.mean - reference_mean) < 1e-4).dump("mean", flip.mean);
    for (auto const& p : expected)
    {
        auto const e = flip.error[p.y * width + p.x];
        CHECK(tg::abs(e - p.error) < 2e-3f).dump("x", p.x).dump("y", p.y).dump("error", e).dump("expected", p.error);
    }

    // the same images decoded already measure the same, and an image against itself measures nothing, but for the GPU's rounding of pow at 0
    auto const linear = co_await flip_of(ctx, image_of(ctx, reference_byte, true), image_of(ctx, test_byte, true), false);
    CHECK(tg::abs(linear.mean - flip.mean) < 1e-4).dump("decoded", linear.mean);
    auto const same = co_await flip_of(ctx, reference, reference, true);
    CHECK(same.mean < 1e-5).dump("same", same.mean);
}

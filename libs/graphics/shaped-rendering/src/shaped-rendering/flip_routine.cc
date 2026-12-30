#include <clean-core/common/assert.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/record/log.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <shaped-graphics/all.hh>
#include <shaped-rendering/flip_routine.hh>
#include <sr_sgl_shaders.hh>
#include <typed-geometry/scalar/scalar.hh>

// The filters are built as NVIDIA's reference builds them (github.com/NVlabs/flip, src/cpp/FLIP.h), in float, so the two agree.

namespace sr
{
namespace
{
namespace file = sgl_shaders::flip;

constexpr auto pi = 3.14159265358979f;

/// Whether `pipeline` built, logging why not.
bool has_built(sg::async_compute_pipeline const& pipeline, cc::string_view entry)
{
    if (pipeline->try_value() != nullptr)
        return true;
    auto const* const why = pipeline->try_error();
    CC_LOG_ERROR("flip: {} did not build{}{}", entry, why != nullptr ? ": " : "",
                 why != nullptr ? why->underlying().to_string() : cc::string());
    return false;
}

/// The contrast sensitivity filter's radius at `ppd`: three standard deviations of its widest Gaussian.
int color_radius(f32 ppd)
{
    auto const widest = 0.04f;
    return int(tg::ceil(3.f * tg::sqrt(widest / (2.f * pi * pi)) * ppd));
}

/// The feature filter's radius at `ppd`.
int feature_radius(f32 ppd)
{
    return int(tg::ceil(3.f * 0.5f * 0.082f * ppd));
}

/// The contrast sensitivity filter at `ppd`, a tap a texel from -color_radius: Y's, Cx's, and Cz's two terms' weights.
/// Y and Cx are each one Gaussian normalized to sum to 1; Cz is the sum of two, each split into the square root of its weight,
/// so its horizontal and vertical pass multiply back to it, the pair normalized together.
cc::vector<tg::vec4f> color_weights(f32 ppd)
{
    auto const r = color_radius(ppd);
    auto const delta = 1.f / ppd;
    auto const gaussian = [](f32 x2, f32 a, f32 b) { return a * tg::sqrt(pi / b) * tg::exp(-pi * pi * x2 / b); };
    auto const gaussian_sqrt
        = [](f32 x2, f32 a, f32 b) { return tg::sqrt(a * tg::sqrt(pi / b)) * tg::exp(-pi * pi * x2 / b); };
    auto out = cc::vector<tg::vec4f>();
    auto sum = tg::vec4f(0, 0, 0, 0);
    for (auto x = 0; x < 2 * r + 1; ++x)
    {
        auto const ix = f32(x - r) * delta;
        auto const x2 = ix * ix;
        auto const w = tg::vec4f(gaussian(x2, 1.f, 0.0047f), gaussian(x2, 1.f, 0.0053f),
                                 gaussian_sqrt(x2, 34.1f, 0.04f), gaussian_sqrt(x2, 13.5f, 0.025f));
        out.push_back(w);
        sum = sum + w;
    }
    auto const cz = 1.f / tg::sqrt(sum[2] * sum[2] + sum[3] * sum[3]);
    for (auto& w : out)
        w = tg::vec4f(w[0] / sum[0], w[1] / sum[1], w[2] * cz, w[3] * cz);
    return out;
}

/// The feature filter at `ppd`, a tap a texel from -feature_radius: a Gaussian's weight, its first and its second derivative's.
/// The Gaussian sums to 1; each derivative's positive weights sum to 1 and its negative ones to -1.
cc::vector<tg::vec4f> feature_weights(f32 ppd)
{
    auto const sd = 0.5f * 0.082f * ppd;
    auto const r = feature_radius(ppd);
    auto out = cc::vector<tg::vec4f>();
    auto g_sum = 0.f;
    auto positive = tg::vec2f(0, 0);
    auto negative = tg::vec2f(0, 0);
    for (auto x = -r; x <= r; ++x)
    {
        auto const xx = f32(x);
        auto const g = tg::exp(-(xx * xx) / (2.f * sd * sd));
        auto const dg = -xx * g;
        auto const ddg = (xx * xx / (sd * sd) - 1.f) * g;
        out.push_back(tg::vec4f(g, dg, ddg, 0.f));
        g_sum += g;
        for (auto k = 0; k < 2; ++k)
        {
            auto const v = k == 0 ? dg : ddg;
            if (v > 0.f)
                positive[k] += v;
            else
                negative[k] -= v;
        }
    }
    for (auto& w : out)
        w = tg::vec4f(w[0] / g_sum, w[1] > 0.f ? w[1] / positive[0] : w[1] / negative[0],
                      w[2] > 0.f ? w[2] / positive[1] : w[2] / negative[1], 0.f);
    return out;
}
} // namespace

cc::shared_async<cc::unit> flip_routine::init(sg::routine_init_scope scope)
{
    auto& ctx = scope.context();
    _prepare = {};
    _horizontal = {};
    _vertical = {};
    _sum = {};

    auto const prepare = file::prepare_cs.acquire_pipeline(ctx);
    auto const horizontal = file::horizontal_cs.acquire_pipeline(ctx);
    auto const vertical = file::vertical_cs.acquire_pipeline(ctx);
    auto const sum = file::sum_cs.acquire_pipeline(ctx);
    co_await cc::async_settled(prepare);
    co_await cc::async_settled(horizontal);
    co_await cc::async_settled(vertical);
    co_await cc::async_settled(sum);
    if (!has_built(prepare, "prepare_cs") || !has_built(horizontal, "horizontal_cs")
        || !has_built(vertical, "vertical_cs") || !has_built(sum, "sum_cs"))
    {
        fail_init(scope);
        co_return;
    }

    _prepare_layout = ctx.cached.acquire_binding_group_layout<file::prepare_io>();
    _horizontal_layout = ctx.cached.acquire_binding_group_layout<file::horizontal_io>();
    _vertical_layout = ctx.cached.acquire_binding_group_layout<file::vertical_io>();
    _sum_layout = ctx.cached.acquire_binding_group_layout<file::sum_io>();
    _prepare = prepare;
    _horizontal = horizontal;
    _vertical = vertical;
    _sum = sum;
    co_return;
}

cc::optional<flip_result> flip_routine::execute(sg::command_list& cmd, flip_input const& input)
{
    CC_ASSERT(input.reference.raw() != nullptr && input.test.raw() != nullptr, "FLIP compares two images");
    CC_ASSERT(input.reference.width() == input.test.width() && input.reference.height() == input.test.height(),
              "FLIP compares images of one size");
    CC_ASSERT(input.pixels_per_degree > 0.f, "the viewing distance is a positive number of pixels a degree");

    auto const self = try_acquire(cmd);
    if (!self.is_ready() || self->_sum == nullptr)
        return {};
    auto& ctx = cmd.context();
    auto const width = int(input.reference.width());
    auto const height = int(input.reference.height());
    auto const ppd = input.pixels_per_degree;
    auto const constants = file::flip_constants{.encoded = input.encoded ? 1 : 0,
                                                .color_radius = color_radius(ppd),
                                                .feature_radius = feature_radius(ppd)};

    auto const image = [&](sg::pixel_format format, sg::texture_usage extra = {})
    {
        return ctx.transient.create_texture_2d({.format = format,
                                                .width = width,
                                                .height = height,
                                                .usage = sg::texture_usage::texture | sg::texture_usage::image | extra});
    };
    auto const rgba = sg::pixel_format::rgba32_float;
    auto const reference_ycc = image(rgba);
    auto const test_ycc = image(rgba);
    auto const reference_color = image(rgba);
    auto const test_color = image(rgba);
    auto const reference_feature = image(rgba);
    auto const test_feature = image(rgba);
    auto const error = image(sg::pixel_format::r32_float, sg::texture_usage::copy_src);
    auto row_sums
        = ctx.transient.create_buffer<f32>(height, sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);
    auto const readonly = sg::buffer_usage::readonly_buffer;
    auto const color = ctx.transient.create_buffer_from_data(cmd, color_weights(ppd), readonly);
    auto const feature = ctx.transient.create_buffer_from_data(cmd, feature_weights(ppd), readonly);
    auto const as_image = [](sg::texture_2d const& t) { return t.as_image_view<sg::pixel_format::rgba32_float>(); };

    auto const run = [&](sg::async_compute_pipeline const& pipeline, auto const& group, int x, int y)
    {
        cmd.compute.bind_pipeline(**pipeline->try_value());
        cmd.compute.bind_group(0, *group);
        cmd.compute.set_inline_constants(constants);
        cmd.compute.dispatch_threads(x, y, 1);
    };
    run(self->_prepare,
        ctx.transient.create_binding_group(cmd, self->_prepare_layout,
                                           file::prepare_io{.reference = input.reference.as_texture_view(),
                                                            .tested = input.test.as_texture_view(),
                                                            .reference_ycc = as_image(reference_ycc),
                                                            .test_ycc = as_image(test_ycc)}),
        width, height);
    run(self->_horizontal,
        ctx.transient.create_binding_group(cmd, self->_horizontal_layout,
                                           file::horizontal_io{.reference_ycc = reference_ycc.as_texture_view(),
                                                               .test_ycc = test_ycc.as_texture_view(),
                                                               .color_weights = color.as_readonly_buffer(),
                                                               .feature_weights = feature.as_readonly_buffer(),
                                                               .reference_color = as_image(reference_color),
                                                               .test_color = as_image(test_color),
                                                               .reference_feature = as_image(reference_feature),
                                                               .test_feature = as_image(test_feature)}),
        width, height);
    run(self->_vertical,
        ctx.transient.create_binding_group(cmd, self->_vertical_layout,
                                           file::vertical_io{.reference_color = reference_color.as_texture_view(),
                                                             .test_color = test_color.as_texture_view(),
                                                             .reference_feature = reference_feature.as_texture_view(),
                                                             .test_feature = test_feature.as_texture_view(),
                                                             .color_weights = color.as_readonly_buffer(),
                                                             .feature_weights = feature.as_readonly_buffer(),
                                                             .error = error.as_image_view<sg::pixel_format::r32_float>()}),
        width, height);
    cmd.compute.bind_pipeline(**self->_sum->try_value());
    cmd.compute.bind_group(
        0, *ctx.transient.create_binding_group(
               cmd, self->_sum_layout,
               file::sum_io{.error = error.as_texture_view(), .row_sums = row_sums.as_readwrite_buffer()}));
    cmd.compute.dispatch_threads(height, 1, 1);
    return flip_result{.error = error, .row_sums = row_sums};
}

f64 flip_routine::mean(cc::span<f32 const> row_sums, i64 pixels)
{
    auto sum = 0.0;
    for (auto const s : row_sums)
        sum += f64(s);
    return pixels > 0 ? sum / f64(pixels) : 0.0;
}
} // namespace sr

#include <babel-serializer/image/image.hh>
#include <clean-core/common/assert.hh>
#include <clean-core/common/log.hh>
#include <clean-core/common/utility.hh> // cc::move
#include <clean-core/platform/environment.hh>
#include <clean-core/streams/file_stream.hh>
#include <clean-core/string/format.hh>
#include <clean-core/string/from_string.hh>
#include <clean-core/thread/async_coroutine.hh>
#include <clean-core/thread/thread_bound_scheduler.hh> // cc::async_resume_on_compute
#include <shaped-graphics/all.hh>
#include <shaped-rendering/capture.hh>

namespace sr
{
namespace
{
/// `<width>x<height>`, or nothing when it does not parse.
/// Both halves must be positive: a zero-sized target would fail resource creation with a far less helpful message.
[[nodiscard]] cc::optional<tg::vec2i> parse_size(cc::string_view s)
{
    auto const x = s.find('x');
    if (x < 0)
        return {};

    auto w = 0;
    auto h = 0;
    if (!cc::from_string(s.subview({.offset = 0, .size = x}), w) || !cc::from_string(s.subview(x + 1), h))
        return {};
    if (w <= 0 || h <= 0)
        return {};

    return tg::vec2i(w, h);
}

/// The container format `path`'s extension names, defaulting to JPEG.
/// The extension is the whole rule: a caller that wants PNG asks for one by naming the file `.png`.
[[nodiscard]] babel::image::format format_of(cc::string_view path)
{
    auto const dot = path.rfind('.');
    if (dot < 0)
        return babel::image::format::jpg;

    auto const ext = path.subview(dot + 1);
    return ext == "png" || ext == "PNG" ? babel::image::format::png : babel::image::format::jpg;
}
} // namespace

capture_request capture_request::from_environment()
{
    auto req = capture_request{};
    req.active = cc::is_environment_flag_set(capture_request_env_var);
    if (!req.active)
        return req;

    if (auto const name = cc::environment_variable(capture_name_env_var); name.has_value())
        req.name = name.value();

    if (auto const out = cc::environment_variable(capture_output_env_var); out.has_value())
        req.output_path = out.value();

    if (auto const size = cc::environment_variable(capture_size_env_var); size.has_value())
    {
        if (auto const parsed = parse_size(size.value()); parsed.has_value())
            req.size = parsed.value();
        else
            CC_LOG_WARNING("capture: ignoring unparseable {} (want <width>x<height>)", capture_size_env_var);
    }

    if (auto const accumulate = cc::environment_variable(capture_accumulate_env_var); accumulate.has_value())
    {
        auto parsed = u32(0);
        if (cc::from_string(accumulate.value(), parsed) && parsed > 0)
            req.accumulate = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_accumulate_env_var);
    }

    if (auto const timeout = cc::environment_variable(capture_timeout_env_var); timeout.has_value())
    {
        auto parsed = 0.0;
        if (cc::from_string(timeout.value(), parsed) && parsed > 0.0)
            req.timeout_seconds = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_timeout_env_var);
    }

    if (auto const budget = cc::environment_variable(capture_budget_env_var); budget.has_value())
    {
        auto parsed = 0.0;
        if (cc::from_string(budget.value(), parsed) && parsed > 0.0)
            req.budget_seconds = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_budget_env_var);
    }

    if (auto const frames = cc::environment_variable(capture_frames_env_var); frames.has_value())
    {
        auto parsed = i32(0);
        if (cc::from_string(frames.value(), parsed) && parsed >= 0)
            req.frames = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_frames_env_var);
    }

    if (auto const fps = cc::environment_variable(capture_fps_env_var); fps.has_value())
    {
        auto parsed = 0.0;
        if (cc::from_string(fps.value(), parsed) && parsed > 0.0)
            req.fps = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_fps_env_var);
    }

    if (auto const time = cc::environment_variable(capture_time_env_var); time.has_value())
    {
        auto parsed = 0.0;
        if (cc::from_string(time.value(), parsed))
            req.start_seconds = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_time_env_var);
    }

    if (auto const iterations = cc::environment_variable(capture_iterations_env_var); iterations.has_value())
    {
        auto parsed = u32(0);
        if (cc::from_string(iterations.value(), parsed))
            req.iterations = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_iterations_env_var);
    }

    if (auto const stride = cc::environment_variable(capture_stride_env_var); stride.has_value())
    {
        auto parsed = i32(0);
        if (cc::from_string(stride.value(), parsed) && parsed >= 1)
            req.stride = parsed;
        else
            CC_LOG_WARNING("capture: ignoring unparseable {}", capture_stride_env_var);
    }

    return req;
}

cc::string capture_frame_path(cc::string_view pattern, i32 index)
{
    // `%d` or `%0Nd`, the one placeholder ffmpeg's image2 demuxer reads back.
    auto const percent = pattern.find('%');
    if (percent >= 0)
    {
        auto end = percent + 1;
        auto width = 0;
        while (end < pattern.size() && pattern[end] >= '0' && pattern[end] <= '9')
            width = width * 10 + (pattern[end++] - '0');
        if (end < pattern.size() && pattern[end] == 'd')
        {
            auto digits = cc::format("{}", index);
            while (digits.size() < width)
                digits = cc::format("0{}", digits);
            return cc::format("{}{}{}", pattern.subview({.offset = 0, .size = percent}), digits,
                              pattern.subview(end + 1));
        }
    }

    // No placeholder: the index goes before the extension, which is what picks the format.
    auto const dot = pattern.rfind('.');
    auto const slash = cc::max(pattern.rfind('/'), pattern.rfind('\\'));
    if (dot < 0 || dot < slash)
        return cc::format("{}_{:05}", pattern, index);
    return cc::format("{}_{:05}{}", pattern.subview({.offset = 0, .size = dot}), index, pattern.subview(dot));
}

namespace
{
/// The readback, converted and written, once the bytes have landed.
[[nodiscard]] cc::result<cc::unit> encode_capture_image(cc::span<byte const> src,
                                                        tg::vec2i size,
                                                        cc::string_view path,
                                                        babel::image::write_options opts)
{
    auto const pixels = isize(size[0]) * isize(size[1]);
    if (src.size() < pixels * 4)
        return cc::error("capture: the readback is smaller than the image it should hold");

    // bgra8_unorm on the GPU, RGB in the file: drop the alpha and swap the two outer channels.
    // The target is opaque — the frame clears it and every view writes over it — so nothing is lost with the alpha.
    auto img = babel::image::image{.width = size[0], .height = size[1], .channels = 3};
    img.pixels.resize_to_uninitialized(pixels * 3);
    for (auto i = isize(0); i < pixels; ++i)
    {
        img.pixels[i * 3 + 0] = src[i * 4 + 2];
        img.pixels[i * 3 + 1] = src[i * 4 + 1];
        img.pixels[i * 3 + 2] = src[i * 4 + 0];
    }

    auto adapter = cc::file_write_stream_adapter::create(path);
    CC_RETURN_IF_ERROR(adapter);

    cc::write_stream out = adapter.value(); // the adapter narrows to the stream babel writes through
    auto written = babel::image::write(out, img, format_of(path), opts);
    CC_RETURN_IF_ERROR(written);

    // The adapter buffers, and its destructor does not drain — so without this the file ends at a 4096-byte boundary,
    // missing whatever was still in the window.
    // A JPEG truncated that way still DECODES, flat-filling the tail from the last DC value, which is why this looks
    // like a rendering artifact rather than a broken file.
    CC_RETURN_IF_ERROR(out.flush());
    return cc::unit{};
}

/// The whole of `texture` streamed back on the async tier, since a full frame outgrows the inline readback ring.
/// A list of its own leaves the texture where the transfer queue reads it, and the read waits on every list submitted before it.
/// A later list that writes the texture waits on the read, so the image is the one drawn before this call.
[[nodiscard]] sg::bytes_future read_back_async(sg::context& ctx, sg::texture_2d const& texture)
{
    auto cmd = ctx.create_command_list();
    cmd->prepare_for_async(texture.raw(), sg::async_direction::download);
    (void)ctx.submit_command_list(cc::move(cmd));
    return ctx.download.bytes_from_texture(texture.raw());
}
} // namespace

cc::shared_async<cc::result<cc::unit>> write_capture_image_async(sg::context& ctx,
                                                                 sg::texture_2d const& texture,
                                                                 cc::string path)
{
    CC_ASSERT(texture.format() == sg::pixel_format::bgra8_unorm, "a capture target must be bgra8_unorm");

    auto const size = tg::vec2i(texture.width(), texture.height());

    // Cold, so it starts wherever its awaiter's scheduler puts it; the list is recorded where the device lives.
    if (auto* const home = ctx.device_home())
        co_await cc::async_resume_on(*home);

    auto const future = read_back_async(ctx, texture);

    // The encode below touches only the bytes and the file, so it may run wherever the download resumes this.
    auto const bytes = co_await future.bytes();
    co_return encode_capture_image(bytes.span(), size, path, {.jpg_quality = 88});
}

sg::bytes_future submit_capture_readback(sg::context& ctx, sg::texture_2d const& texture)
{
    CC_ASSERT(texture.format() == sg::pixel_format::bgra8_unorm, "a capture target must be bgra8_unorm");

    return read_back_async(ctx, texture);
}

cc::shared_async<cc::result<cc::unit>> encode_capture_image_async(sg::bytes_future readback,
                                                                  tg::vec2i size,
                                                                  cc::string path,
                                                                  babel::image::write_options opts)
{
    // Held before awaiting, since a reference bound to a co_await on a temporary dangles.
    auto const landing = readback.bytes();
    auto const& bytes = co_await landing;
    // Off whatever thread pushed the readback: an encode takes up to a few hundred ms, and a readback actor must not wait on it.
    co_await cc::async_resume_on_compute();
    co_return encode_capture_image(bytes.span(), size, path, opts);
}
} // namespace sr

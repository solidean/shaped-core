#include <clean-core/common/utility.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/math/bit.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/copy.hh>
#include <shaped-graphics/resource/impl/texture_copy_region.hh>
#include <shaped-graphics/resource/pixel_format.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/resource/raw_texture.hh>
#include <typed-geometry/scalar/half_float.hh>

namespace sg
{
namespace
{
// How much a fill or a clear that falls back to an upload stages at once.
constexpr isize fallback_chunk_bytes = isize(1) << 20;

[[nodiscard]] f32 channel_float(impl::texture_clear_value const& value, int channel)
{
    return cc::bit_cast<f32>(value.words[channel]);
}

// Round to nearest of a value already scaled to an integer range; NaN, which a clamp lets through, becomes 0.
[[nodiscard]] u32 round_scaled(f32 v, f32 lo, f32 hi, f32 scale)
{
    if (!(v >= lo))
        v = v == v ? lo : 0.0f;
    if (v > hi)
        v = hi;
    auto const scaled = v * scale;
    return u32(i32(scaled < 0 ? scaled - 0.5f : scaled + 0.5f));
}

[[nodiscard]] u32 unorm(f32 v, int bits)
{
    return round_scaled(v, 0.0f, 1.0f, f32((1u << bits) - 1));
}

[[nodiscard]] u32 snorm(f32 v, int bits)
{
    return round_scaled(v, -1.0f, 1.0f, f32((1u << (bits - 1)) - 1)) & ((1u << bits) - 1);
}

// An unsigned float of a 5-bit exponent (bias 15) and `mantissa_bits` of mantissa, as R11G11B10 stores its channels.
// Rounds to nearest even; a negative value becomes 0 and an overflow infinity.
[[nodiscard]] u32 small_unsigned_float(f32 v, int mantissa_bits)
{
    auto const bits = cc::bit_cast<u32>(v);
    auto const exponent_field = (bits >> 23) & 0xffu;
    auto const mantissa = bits & 0x7fffffu;
    auto const infinity = u32(0x1f) << mantissa_bits;
    if (exponent_field == 0xffu)
        return mantissa != 0 ? infinity | 1u : ((bits >> 31) != 0 ? 0u : infinity);
    if ((bits >> 31) != 0 || exponent_field == 0)
        return 0;
    auto const exponent = int(exponent_field) - 127 + 15;
    if (exponent >= 31)
        return infinity;

    // The significand in units of the small format's ulp, which below its normal range is the denormal one.
    auto const shift = 23 - mantissa_bits + (exponent <= 0 ? 1 - exponent : 0);
    if (shift >= 26)
        return 0;
    auto const significand = u64(mantissa | 0x800000u);
    auto quotient = significand >> shift;
    auto const remainder = significand & ((u64(1) << shift) - 1);
    auto const half = u64(1) << (shift - 1);
    if (remainder > half || (remainder == half && (quotient & 1) != 0))
        ++quotient;
    if (exponent <= 0)
        return u32(quotient);
    // A rounding carry out of the mantissa lands in the exponent, which is the right next value.
    auto const encoded = (u32(exponent) << mantissa_bits) + u32(quotient) - (u32(1) << mantissa_bits);
    return cc::min(encoded, infinity);
}

[[nodiscard]] int channel_count(pixel_format format)
{
    switch (format)
    {
    case pixel_format::r8_unorm:
    case pixel_format::r8_snorm:
    case pixel_format::r8_uint:
    case pixel_format::r8_sint:
    case pixel_format::r16_float:
    case pixel_format::r16_uint:
    case pixel_format::r16_sint:
    case pixel_format::r16_unorm:
    case pixel_format::r16_snorm:
    case pixel_format::r32_float:
    case pixel_format::r32_uint:
    case pixel_format::r32_sint:
        return 1;
    case pixel_format::rg8_unorm:
    case pixel_format::rg8_snorm:
    case pixel_format::rg8_uint:
    case pixel_format::rg8_sint:
    case pixel_format::rg16_float:
    case pixel_format::rg16_uint:
    case pixel_format::rg16_sint:
    case pixel_format::rg16_unorm:
    case pixel_format::rg16_snorm:
    case pixel_format::rg32_float:
    case pixel_format::rg32_uint:
    case pixel_format::rg32_sint:
        return 2;
    default:
        return 4;
    }
}

// The bytes of one texel of `format` holding `value`, into `out`; returns how many there are.
// `format` is one a clear accepts: a color format with no block compression and no sRGB encoding.
[[nodiscard]] isize encode_clear_texel(pixel_format format, impl::texture_clear_value const& value, byte (&out)[16])
{
    auto const put = [&](isize at, u32 word, isize bytes)
    {
        for (auto i = isize(0); i < bytes; ++i)
            out[at + i] = byte((word >> (8 * i)) & 0xffu);
    };
    auto const channels = channel_count(format);
    auto const per_channel = [&](isize bytes, auto&& encode)
    {
        for (auto c = 0; c < channels; ++c)
            put(c * bytes, encode(c), bytes);
        return channels * bytes;
    };
    auto const word = [&](int c) { return value.words[c]; };

    switch (format)
    {
    case pixel_format::bgra8_unorm:
        put(0, unorm(channel_float(value, 2), 8), 1);
        put(1, unorm(channel_float(value, 1), 8), 1);
        put(2, unorm(channel_float(value, 0), 8), 1);
        put(3, unorm(channel_float(value, 3), 8), 1);
        return 4;
    case pixel_format::rgb10a2_unorm:
        put(0,
            unorm(channel_float(value, 0), 10) | unorm(channel_float(value, 1), 10) << 10
                | unorm(channel_float(value, 2), 10) << 20 | unorm(channel_float(value, 3), 2) << 30,
            4);
        return 4;
    case pixel_format::rg11b10_float:
        put(0,
            small_unsigned_float(channel_float(value, 0), 6) | small_unsigned_float(channel_float(value, 1), 6) << 11
                | small_unsigned_float(channel_float(value, 2), 5) << 22,
            4);
        return 4;

    case pixel_format::r8_unorm:
    case pixel_format::rg8_unorm:
    case pixel_format::rgba8_unorm:
        return per_channel(1, [&](int c) { return unorm(channel_float(value, c), 8); });
    case pixel_format::r8_snorm:
    case pixel_format::rg8_snorm:
    case pixel_format::rgba8_snorm:
        return per_channel(1, [&](int c) { return snorm(channel_float(value, c), 8); });
    case pixel_format::r16_unorm:
    case pixel_format::rg16_unorm:
    case pixel_format::rgba16_unorm:
        return per_channel(2, [&](int c) { return unorm(channel_float(value, c), 16); });
    case pixel_format::r16_snorm:
    case pixel_format::rg16_snorm:
    case pixel_format::rgba16_snorm:
        return per_channel(2, [&](int c) { return snorm(channel_float(value, c), 16); });
    case pixel_format::r16_float:
    case pixel_format::rg16_float:
    case pixel_format::rgba16_float:
        return per_channel(2, [&](int c) { return u32(tg::f16(channel_float(value, c)).bits()); });
    case pixel_format::r8_uint:
    case pixel_format::r8_sint:
    case pixel_format::rg8_uint:
    case pixel_format::rg8_sint:
    case pixel_format::rgba8_uint:
    case pixel_format::rgba8_sint:
        return per_channel(1, word);
    case pixel_format::r16_uint:
    case pixel_format::r16_sint:
    case pixel_format::rg16_uint:
    case pixel_format::rg16_sint:
    case pixel_format::rgba16_uint:
    case pixel_format::rgba16_sint:
        return per_channel(2, word);
    case pixel_format::r32_float:
    case pixel_format::rg32_float:
    case pixel_format::rgba32_float:
    case pixel_format::r32_uint:
    case pixel_format::r32_sint:
    case pixel_format::rg32_uint:
    case pixel_format::rg32_sint:
    case pixel_format::rgba32_uint:
    case pixel_format::rgba32_sint:
        return per_channel(4, word);
    default:
        CC_UNREACHABLE("a clear's format is a color format with no block compression and no sRGB encoding");
    }
}
} // namespace

isize buffer_texture_row_pitch(pixel_format format, int width)
{
    auto const extent = format_block_extent(format);
    auto const blocks = (isize(width) + extent - 1) / extent;
    auto const bytes = blocks * format_block_size(format);
    return (bytes + buffer_texture_row_pitch_alignment - 1) / buffer_texture_row_pitch_alignment
         * buffer_texture_row_pitch_alignment;
}

void command_list_copy_scope::buffer_to_texture(buffer_texture_copy args)
{
    CC_ASSERT(args.src != nullptr, "copy source buffer is null");
    CC_ASSERT(args.dst != nullptr, "copy dest texture is null");
    CC_ASSERT(args.src->usage().has(buffer_usage::copy_src), "copy source buffer must have buffer_usage::copy_src");
    CC_ASSERT(args.dst->usage().has(texture_usage::copy_dst), "copy target texture must have texture_usage::copy_dst");
    impl::assert_writable_from_bytes(args.dst);
    impl::assert_valid_subresource(args.dst, args.subresource);
    _cmd.check_copy_outside_rendering_targets(args.dst.get(), args.subresource, "a copy into a texture");

    auto const box
        = args.region.has_value() ? args.region.value() : impl::full_subresource_region(args.dst, args.subresource);
    impl::assert_texture_region_in_bounds(args.dst, args.subresource, box);
    if (box.is_empty())
        return; // no-op

    CC_ASSERT(args.src_row_pitch_in_bytes > 0 && args.src_row_pitch_in_bytes % buffer_texture_row_pitch_alignment == 0,
              "a buffer's row pitch for a texture copy must be a positive multiple of "
              "buffer_texture_row_pitch_alignment");
    CC_ASSERT(args.src_offset_in_bytes >= 0 && args.src_offset_in_bytes % buffer_texture_offset_alignment == 0,
              "a buffer's offset for a texture copy must be a multiple of buffer_texture_offset_alignment");

    // Rows count in blocks, and the last row of the last slice need not be padded out to the pitch.
    auto const format = args.dst->description().format;
    auto const extent = format_block_extent(format);
    auto const rows = (isize(box.size[1]) + extent - 1) / extent;
    auto const row_bytes = (isize(box.size[0]) + extent - 1) / extent * format_block_size(format);
    CC_ASSERT(args.src_row_pitch_in_bytes >= row_bytes, "a buffer's row pitch is shorter than one row of the region");
    auto const needed = args.src_row_pitch_in_bytes * (rows * isize(box.size[2]) - 1) + row_bytes;
    CC_ASSERT(args.src_offset_in_bytes + needed <= args.src->size_in_bytes(), "the buffer ends before the region's "
                                                                              "last row");

    _cmd.copy_buffer_to_texture(cc::move(args.src), args.src_offset_in_bytes, args.src_row_pitch_in_bytes,
                                cc::move(args.dst), args.subresource, box);
}

void command_list_copy_scope::texture_to_buffer(texture_buffer_copy args)
{
    CC_ASSERT(args.src != nullptr, "copy source texture is null");
    CC_ASSERT(args.dst != nullptr, "copy dest buffer is null");
    CC_ASSERT(args.src->usage().has(texture_usage::copy_src), "copy source texture must have texture_usage::copy_src");
    CC_ASSERT(args.dst->usage().has(buffer_usage::copy_dst), "copy target buffer must have buffer_usage::copy_dst");
    impl::assert_writable_from_bytes(args.src);
    impl::assert_valid_subresource(args.src, args.subresource);
    _cmd.check_copy_outside_rendering_targets(args.src.get(), args.subresource, "a copy out of a texture");

    auto const box
        = args.region.has_value() ? args.region.value() : impl::full_subresource_region(args.src, args.subresource);
    impl::assert_texture_region_in_bounds(args.src, args.subresource, box);
    if (box.is_empty())
        return; // no-op

    CC_ASSERT(args.dst_row_pitch_in_bytes > 0 && args.dst_row_pitch_in_bytes % buffer_texture_row_pitch_alignment == 0,
              "a buffer's row pitch for a texture copy must be a positive multiple of "
              "buffer_texture_row_pitch_alignment");
    CC_ASSERT(args.dst_offset_in_bytes >= 0 && args.dst_offset_in_bytes % buffer_texture_offset_alignment == 0,
              "a buffer's offset for a texture copy must be a multiple of buffer_texture_offset_alignment");

    // Rows count in blocks, and the last row of the last slice need not be padded out to the pitch.
    auto const format = args.src->description().format;
    auto const extent = format_block_extent(format);
    auto const rows = (isize(box.size[1]) + extent - 1) / extent;
    auto const row_bytes = (isize(box.size[0]) + extent - 1) / extent * format_block_size(format);
    CC_ASSERT(args.dst_row_pitch_in_bytes >= row_bytes, "a buffer's row pitch is shorter than one row of the region");
    auto const needed = args.dst_row_pitch_in_bytes * (rows * isize(box.size[2]) - 1) + row_bytes;
    CC_ASSERT(args.dst_offset_in_bytes + needed <= args.dst->size_in_bytes(), "the buffer ends before the region's "
                                                                              "last row");

    _cmd.copy_texture_to_buffer(cc::move(args.src), args.subresource, box, cc::move(args.dst), args.dst_offset_in_bytes,
                                args.dst_row_pitch_in_bytes);
}

void command_list_copy_scope::texture_to_texture(texture_texture_copy args)
{
    CC_ASSERT(args.src != nullptr, "copy source texture is null");
    CC_ASSERT(args.dst != nullptr, "copy dest texture is null");
    CC_ASSERT(args.src->usage().has(texture_usage::copy_src), "copy source texture must have texture_usage::copy_src");
    CC_ASSERT(args.dst->usage().has(texture_usage::copy_dst), "copy target texture must have texture_usage::copy_dst");
    CC_ASSERT(args.src->description().format == args.dst->description().format,
              "a texture copy's source and destination must have the same format");
    impl::assert_writable_from_bytes(args.dst);
    impl::assert_valid_subresource(args.src, args.src_subresource);
    impl::assert_valid_subresource(args.dst, args.dst_subresource);
    CC_ASSERT(args.src.get() != args.dst.get() || args.src_subresource != args.dst_subresource,
              "a texture copy within one texture must be between two different subresources");
    _cmd.check_copy_outside_rendering_targets(args.dst.get(), args.dst_subresource, "a copy into a texture");
    _cmd.check_copy_outside_rendering_targets(args.src.get(), args.src_subresource, "a copy out of a texture");

    auto const box
        = args.region.has_value() ? args.region.value() : impl::full_subresource_region(args.src, args.src_subresource);
    impl::assert_texture_region_in_bounds(args.src, args.src_subresource, box);
    impl::assert_texture_region_in_bounds(args.dst, args.dst_subresource,
                                          texture_region{.offset = args.dst_offset, .size = box.size});
    if (box.is_empty())
        return; // no-op

    _cmd.copy_texture_to_texture(cc::move(args.src), args.src_subresource, box, cc::move(args.dst),
                                 args.dst_subresource, args.dst_offset);
}

void command_list_copy_scope::buffer_bytes_region(buffer_bytes_copy args)
{
    _cmd.copy_buffer_region(cc::move(args.src), cc::move(args.dst), args.src_offset_in_bytes, args.dst_offset_in_bytes,
                            args.size_in_bytes);
}

void command_list_copy_scope::fill_buffer(buffer_fill args)
{
    CC_ASSERT(args.dst != nullptr, "fill target buffer is null");
    CC_ASSERT(!args.dst->is_expired(), "fill target is a transient buffer used past its epoch (expired)");
    CC_ASSERT(args.dst->usage().has(buffer_usage::copy_dst), "fill target buffer must have buffer_usage::copy_dst");
    auto const size = args.size_in_bytes.value_or(args.dst->size_in_bytes() - args.offset_in_bytes);
    CC_ASSERT(args.offset_in_bytes >= 0 && args.offset_in_bytes % 4 == 0, "a fill's offset must be a non-negative "
                                                                          "multiple of 4");
    CC_ASSERT(size >= 0 && size % 4 == 0, "a fill's size must be a non-negative multiple of 4");
    CC_ASSERT(args.offset_in_bytes + size <= args.dst->size_in_bytes(), "a fill's range is out of the buffer's bounds");
    if (size == 0)
        return; // no-op
    _cmd.copy_fill_buffer(cc::move(args.dst), args.offset_in_bytes, size, args.value);
}

void command_list_copy_scope::clear_texture_float(texture_clear_float args)
{
    CC_ASSERT(args.texture != nullptr, "clear target texture is null");
    CC_ASSERT(!is_integer_format(args.texture->format()), "clear_texture_float clears a float, unorm or snorm format; "
                                                          "an integer one takes clear_texture_uint");
    auto value = impl::texture_clear_value{.is_integer = false};
    for (auto c = 0; c < 4; ++c)
        value.words[c] = cc::bit_cast<u32>(args.value[c]);
    clear_texture(cc::move(args.texture), args.range, value);
}

void command_list_copy_scope::clear_texture_uint(texture_clear_uint args)
{
    CC_ASSERT(args.texture != nullptr, "clear target texture is null");
    CC_ASSERT(is_integer_format(args.texture->format()), "clear_texture_uint clears a _uint or _sint format; any other "
                                                         "takes clear_texture_float");
    auto value = impl::texture_clear_value{.is_integer = true};
    for (auto c = 0; c < 4; ++c)
        value.words[c] = args.value[c];
    clear_texture(cc::move(args.texture), args.range, value);
}

void command_list_copy_scope::clear_texture(raw_texture_handle const& texture,
                                            cc::optional<subresource_range> range,
                                            impl::texture_clear_value const& value)
{
    CC_ASSERT(!texture->is_expired(), "clear target is a transient texture used past its epoch (expired)");
    CC_ASSERT(texture->usage().has(texture_usage::copy_dst), "clear target texture must have texture_usage::copy_dst");
    CC_ASSERT(supports_typed_uav(texture->format()), "a clear's format must be a color format with no block "
                                                     "compression and no sRGB encoding");
    CC_ASSERT(!texture->is_multisampled(), "a multisampled texture cannot be cleared outside a rendering scope");

    auto const whole
        = subresource_range::whole({.mip_count = texture->mip_levels(), .array_count = texture->array_layers()});
    auto const r = range.value_or(whole);
    CC_ASSERT(r.mip_range.start >= 0 && r.mip_range.end <= whole.mip_range.end && r.array_range.start >= 0
                  && r.array_range.end <= whole.array_range.end && r.aspect_range.start == 0 && r.aspect_range.end == 1,
              "a clear's range is out of the texture's subresources");
    if (r.is_empty())
        return; // no-op
    for (auto mip = r.mip_range.start; mip < r.mip_range.end; ++mip)
        for (auto layer = r.array_range.start; layer < r.array_range.end; ++layer)
            _cmd.check_copy_outside_rendering_targets(texture.get(), {.mip_level = int(mip), .array_layer = int(layer)},
                                                      "a clear of a texture");
    _cmd.copy_clear_texture(texture, r, value);
}

void command_list::copy_fill_buffer(raw_buffer_handle const& dst, isize offset_in_bytes, isize size_in_bytes, u32 value)
{
    // Chunked, so a large fill never needs its whole size in staging at once.
    auto const words = cc::vector<u32>::create_filled(cc::min(size_in_bytes, fallback_chunk_bytes) / 4, value);
    auto const bytes = cc::as_bytes(words);
    for (auto done = isize(0); done < size_in_bytes; done += fallback_chunk_bytes)
    {
        auto const n = cc::min(fallback_chunk_bytes, size_in_bytes - done);
        _stats.add(stat::bytes_uploaded_inline, n);
        upload_bytes_to_buffer(dst, bytes.subspan(cc::offset_size{.offset = 0, .size = n}), offset_in_bytes + done);
    }
}

void command_list::copy_clear_texture(raw_texture_handle const& texture,
                                      subresource_range const& range,
                                      impl::texture_clear_value const& value)
{
    byte texel[16] = {};
    auto const texel_bytes = encode_clear_texel(texture->format(), value, texel);

    // One band of rows at a time, of at most a chunk, filled with the texel once and reused for every band.
    auto pattern = cc::vector<byte>();
    for (auto mip = range.mip_range.start; mip < range.mip_range.end; ++mip)
        for (auto layer = range.array_range.start; layer < range.array_range.end; ++layer)
        {
            auto const sub = subresource_index{.mip_level = int(mip), .array_layer = int(layer)};
            auto const box = impl::full_subresource_region(texture, sub);
            auto const row_bytes = isize(box.size[0]) * texel_bytes;
            auto const band_rows = cc::max(isize(1), fallback_chunk_bytes / row_bytes);
            auto const band_bytes = cc::min(band_rows, isize(box.size[1])) * row_bytes;
            while (pattern.size() < band_bytes)
                for (auto i = isize(0); i < texel_bytes; ++i)
                    pattern.push_back(texel[i]);

            for (auto z = 0; z < box.size[2]; ++z)
                for (auto y = isize(0); y < box.size[1]; y += band_rows)
                {
                    auto const rows = cc::min(band_rows, isize(box.size[1]) - y);
                    auto const region = texture_region{.offset = tg::pos3i(0, int(y), z),
                                                       .size = tg::vec3i(box.size[0], int(rows), 1)};
                    _stats.add(stat::bytes_uploaded_inline, rows * row_bytes);
                    upload_bytes_to_texture(
                        texture,
                        cc::span<byte const>(pattern).subspan(cc::offset_size{.offset = 0, .size = rows * row_bytes}),
                        sub, region);
                }
        }
}
} // namespace sg

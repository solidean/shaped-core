#pragma once

#include <clean-core/common/utility.hh>
#include <clean-core/error/optional.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/subresource.hh>
#include <shaped-graphics/resource/texture_region.hh>
#include <typed-geometry/linalg/vec.hh>

#include <type_traits>

/// Arguments for a byte-granularity buffer→buffer region copy (cmd.copy.buffer_bytes_region).
/// The required fields — src, dst, size_in_bytes — have no default, so omitting one warns.
/// The offsets are optional and default to 0.
struct sg::buffer_bytes_copy
{
    raw_buffer_handle src;         ///< copy source; must not be null; needs buffer_usage::copy_src
    raw_buffer_handle dst;         ///< copy destination; must not be null; needs buffer_usage::copy_dst
    isize size_in_bytes;           ///< bytes to copy; 0 is a valid no-op
    isize src_offset_in_bytes = 0; ///< byte offset into src
    isize dst_offset_in_bytes = 0; ///< byte offset into dst
};

/// Typed variant in units of T (cmd.copy.buffer_data_region<T>) — count and offsets are in elements of T, like taking a subspan on both sides.
/// For sub-element (byte) granularity, use the buffer_bytes_region escape hatch.
template <class T>
struct sg::buffer_data_copy
{
    raw_buffer_handle src;
    raw_buffer_handle dst;
    isize count;          ///< number of T elements to copy
    isize src_offset = 0; ///< element offset into src
    isize dst_offset = 0; ///< element offset into dst
};

namespace sg
{
/// What a buffer's row pitch must be a multiple of to be copied into a texture, on every backend.
/// D3D12 and WebGPU both ask for 256; Vulkan and Metal accept it.
inline constexpr isize buffer_texture_row_pitch_alignment = 256;

/// What a buffer offset must be a multiple of to be copied into a texture, on every backend; D3D12's placement alignment.
inline constexpr isize buffer_texture_offset_alignment = 512;

/// The smallest legal row pitch for `width` texels of `format`: one row of texels, or of blocks for a block-compressed
/// format, rounded up to `buffer_texture_row_pitch_alignment`.
[[nodiscard]] isize buffer_texture_row_pitch(pixel_format format, int width);
} // namespace sg

/// Arguments for a GPU copy from a buffer into one subresource of a texture (cmd.copy.buffer_to_texture).
///
/// The buffer holds the region row after row, `src_row_pitch_in_bytes` apart, and depth slice after depth slice.
/// A row of a block-compressed format is a row of blocks, so a 4x4-block format's region of height h is ceil(h / 4) rows.
/// This is the copy a compute shader's output takes into a texture it could not write directly, such as a BC encoder's.
/// `dst` must not have a depth or depth-stencil format: the backends disagree on a depth texel's buffer layout, and WebGPU refuses the copy.
/// Reading depth back, through `cmd.download` or `ctx.download`, is fine on every backend.
struct sg::buffer_texture_copy
{
    raw_buffer_handle src;                    ///< copy source; must not be null; needs buffer_usage::copy_src
    raw_texture_handle dst;                   ///< copy destination; must not be null; needs texture_usage::copy_dst
    isize src_row_pitch_in_bytes;             ///< a multiple of buffer_texture_row_pitch_alignment, at least one row
    isize src_offset_in_bytes = 0;            ///< a multiple of buffer_texture_offset_alignment
    subresource_index subresource = {};       ///< the one subresource written
    cc::optional<texture_region> region = {}; ///< the box written; none is the whole subresource
};

/// Arguments for a GPU copy from one subresource of a texture into a buffer (cmd.copy.texture_to_buffer), buffer_texture_copy's mirror.
///
/// The buffer receives the region row after row, `dst_row_pitch_in_bytes` apart, and depth slice after depth slice;
/// the bytes between one row's end and the next row's start are left as they were.
/// A row of a block-compressed format is a row of blocks, as it is for buffer_texture_copy.
/// This is the copy a compute shader reads a texture through as plain words, or a texture's texels take into a buffer another copy writes on.
/// `src` must not have a depth or depth-stencil format, for buffer_texture_copy's reason; reading depth back goes through `cmd.download`.
struct sg::texture_buffer_copy
{
    raw_texture_handle src;                   ///< copy source; must not be null; needs texture_usage::copy_src
    raw_buffer_handle dst;                    ///< copy destination; must not be null; needs buffer_usage::copy_dst
    isize dst_row_pitch_in_bytes;             ///< a multiple of buffer_texture_row_pitch_alignment, at least one row
    isize dst_offset_in_bytes = 0;            ///< a multiple of buffer_texture_offset_alignment
    subresource_index subresource = {};       ///< the one subresource read
    cc::optional<texture_region> region = {}; ///< the box read; none is the whole subresource
};

/// Arguments for a GPU copy of a box of one texture's subresource into another subresource (cmd.copy.texture_to_texture).
///
/// **Both textures must have the same format**, texel for texel, and the box must fit both; a block-compressed one's is block-aligned.
/// They may be one texture, between two different subresources, such as a mip into the next.
/// Neither may have a depth or depth-stencil format: WebGPU copies those only whole, and the copy is kept to what every backend takes.
struct sg::texture_texture_copy
{
    raw_texture_handle src;                    ///< copy source; must not be null; needs texture_usage::copy_src
    raw_texture_handle dst;                    ///< copy destination; must not be null; needs texture_usage::copy_dst
    subresource_index src_subresource = {};    ///< the one subresource read
    subresource_index dst_subresource = {};    ///< the one subresource written
    cc::optional<texture_region> region = {};  ///< the box read; none is the whole source subresource
    tg::pos3i dst_offset = tg::pos3i(0, 0, 0); ///< where the box's corner lands in the destination
};

/// Arguments for filling a byte range of a buffer with one repeated 32-bit word (cmd.copy.fill_buffer).
/// The offset and the size must be multiples of 4, which is what Vulkan and WebGPU accept.
struct sg::buffer_fill
{
    raw_buffer_handle dst;                  ///< must not be null; needs buffer_usage::copy_dst
    u32 value;                              ///< the word written at every 4-byte step, in the host's byte order
    isize offset_in_bytes = 0;              ///< a multiple of 4
    cc::optional<isize> size_in_bytes = {}; ///< a multiple of 4; none fills from the offset to the buffer's end
};

/// Arguments for clearing a texture of a float, unorm or snorm format to one value (cmd.copy.clear_texture_float).
/// The value is what a shader would write: each channel converts to the format the way an image store converts it.
struct sg::texture_clear_float
{
    raw_texture_handle texture;                 ///< must not be null; needs texture_usage::copy_dst
    tg::vec4f value;                            ///< r, g, b, a; channels the format lacks are ignored
    cc::optional<subresource_range> range = {}; ///< the mips and layers cleared; none is the whole texture
};

/// Arguments for clearing a texture of an integer format to one value (cmd.copy.clear_texture_uint).
/// Each channel keeps its low bits, so a `_sint` format takes the two's-complement pattern of the value it should hold.
struct sg::texture_clear_uint
{
    raw_texture_handle texture;                 ///< must not be null; needs texture_usage::copy_dst
    tg::vec<4, u32> value;                      ///< r, g, b, a; channels the format lacks are ignored
    cc::optional<subresource_range> range = {}; ///< the mips and layers cleared; none is the whole texture
};

namespace sg::impl
{
/// A clear value as the backends take it: four words, which are float bits unless `is_integer`.
struct texture_clear_value
{
    u32 words[4] = {};
    bool is_integer = false;
};
} // namespace sg::impl

/// Device→device copy facade for a command list, reached as `cmd.copy`.
/// Buffer regions, and texture boxes into a buffer, out of one, and into another texture.
/// Fills and clears live here too: they are transfer writes, and every backend orders them as one.
/// See libs/graphics/shaped-graphics/docs/concepts/command-recording.md.
class sg::command_list_copy_scope
{
public:
    /// Copies `size_in_bytes` from `src` to `dst`, each starting at its byte offset.
    /// `src` needs buffer_usage::copy_src and `dst` buffer_usage::copy_dst.
    /// The copy runs on the GPU and executes in-order with the other commands in this list.
    /// A zero-size copy is a no-op, and copying within one buffer is allowed only if the source and destination ranges do not overlap.
    /// Precondition: each offset + size_in_bytes <= that buffer's size.
    void buffer_bytes_region(buffer_bytes_copy args);

    /// Copies `count` elements of a trivially-copyable type; count and offsets are in elements of T.
    /// See buffer_bytes_region.
    template <class T>
    void buffer_data_region(buffer_data_copy<T> args)
    {
        static_assert(std::is_trivially_copyable_v<T>, "copy element type must be trivially copyable");
        auto const stride = isize(sizeof(T));
        buffer_bytes_region({.src = cc::move(args.src),
                             .dst = cc::move(args.dst),
                             .size_in_bytes = args.count * stride,
                             .src_offset_in_bytes = args.src_offset * stride,
                             .dst_offset_in_bytes = args.dst_offset * stride});
    }

    /// Copies `args.src`, laid out row by row, into a region of one subresource of `args.dst`.
    /// The copy runs on the GPU in order with this list's other commands, and the write is visible to later ones.
    /// An empty region is a no-op.
    /// Preconditions: the pitch and offset keep their alignments, the region is in bounds and block-aligned, the buffer
    /// holds every row the region needs, and the subresource is not one an open rendering scope draws into.
    void buffer_to_texture(buffer_texture_copy args);

    /// Copies a box of one subresource of `args.src` into one subresource of `args.dst`, texel for texel.
    /// The copy runs on the GPU in order with this list's other commands, and the write is visible to later ones.
    /// An empty box is a no-op.
    /// Preconditions: one format on both sides, not a depth one; the box in bounds of both and block-aligned;
    /// two different subresources where the textures are one; and the destination not one an open rendering scope draws into.
    void texture_to_texture(texture_texture_copy args);

    /// Copies a region of one subresource of `args.src` into `args.dst`, laid out row by row: buffer_to_texture's mirror.
    /// The copy runs on the GPU in order with this list's other commands, and the write is visible to later ones.
    /// An empty region is a no-op.
    /// Preconditions: the pitch and offset keep their alignments, the region is in bounds and block-aligned, the buffer
    /// has room for every row the region gives, and the subresource is not one an open rendering scope draws into.
    void texture_to_buffer(texture_buffer_copy args);

    /// Writes `args.value` into every 4-byte word of the range, in order with this list's other commands.
    /// An empty range is a no-op.
    /// Native on vulkan, on dx12 where the buffer has buffer_usage::readwrite_buffer, on webgpu for a zero and on metal
    /// for a word of four equal bytes; otherwise the words are uploaded, which costs their size in staging.
    /// Preconditions: the offset and size are multiples of 4, and the range is in bounds.
    void fill_buffer(buffer_fill args);

    /// Clears every subresource of `args.range` to `args.value`, in order with this list's other commands.
    /// Native on vulkan, and on dx12 where the texture has texture_usage::image; otherwise the texels are uploaded,
    /// which costs a subresource's size in staging.
    /// Preconditions: the format is a float, unorm or snorm one `supports_typed_uav` allows, the texture is not
    /// multisampled, and no subresource of the range is one an open rendering scope draws into.
    void clear_texture_float(texture_clear_float args);

    /// clear_texture_float for a `_uint` or `_sint` format.
    void clear_texture_uint(texture_clear_uint args);

    // Pinned to its owning command list: neither copyable nor movable.
    command_list_copy_scope(command_list_copy_scope const&) = delete;
    command_list_copy_scope(command_list_copy_scope&&) = delete;
    command_list_copy_scope& operator=(command_list_copy_scope const&) = delete;
    command_list_copy_scope& operator=(command_list_copy_scope&&) = delete;

private:
    // Only a command list constructs its own scope, and the scope reaches the list's protected backend virtuals — mutual friendship.
    friend class command_list;
    explicit command_list_copy_scope(command_list& cmd) : _cmd(cmd) {}

    void clear_texture(raw_texture_handle const& texture,
                       cc::optional<subresource_range> range,
                       impl::texture_clear_value const& value);

    command_list& _cmd;
};

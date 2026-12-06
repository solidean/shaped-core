#pragma once

#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics/barrier/freeze.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/pixel_format.hh>
#include <shaped-graphics/types.hh>

#include <atomic>

/// Rank of a texture's coordinate grid — how many spatial axes it has.
/// Array-ness, cube-ness and multisampling are orthogonal, carried separately on texture_description rather than as extra dimensions.
enum class sg::texture_dimension : sg::u8
{
    d1, ///< width only
    d2, ///< width + height
    d3, ///< width + height + depth
};

/// The immutable shape of a texture: everything a backend needs to allocate the GPU resource.
/// Shape is derived, not duplicated in redundant flags — libs/graphics/shaped-graphics/docs/concepts/textures.md has the reasoning.
///   - `dimension` alone decides which extents are meaningful: d1 -> width, d2 -> +height, d3 -> +depth.
///     The rest stay 1.
///   - `array_layers` is nullopt for a non-array texture and a count, 1 included, for an array.
///     So a plain 2D texture is distinct from a single-slice 2D array, with no separate flag to keep in step.
///   - `is_cube` is orthogonal: a cube array is `is_cube` plus `array_layers = N`, which is `6 * N` faces internally.
struct sg::texture_description
{
    pixel_format format = pixel_format::undefined;
    texture_dimension dimension = texture_dimension::d2;

    int width = 1;
    int height = 1; ///< meaningful for d2 / d3
    int depth = 1;  ///< meaningful for d3

    int mip_levels = 1;
    cc::optional<int> array_layers = {}; ///< nullopt = not an array; a value (incl. 1) = array slice count
    int sample_count = 1;                ///< > 1 = multisampled
    bool is_cube = false;

    texture_usages usage = {};

    /// The layout the texture rests in before anything has used it; nullopt derives one from `usage`.
    ///
    /// A texture has to start somewhere, and "nowhere" is not available: Vulkan creates an image in
    /// VK_IMAGE_LAYOUT_UNDEFINED, which cannot be the *destination* of a barrier, so a tracker that rests textures
    /// there has no layout to hand one list back to while another is still recording.
    /// The backend therefore transitions the texture into this layout once, before the first list to touch it runs.
    ///
    /// Set it where the resting layout is known and the derivation would guess worse — a texture that is sampled far
    /// more often than it is written, say.
    /// `undefined` and `present` are rejected: the first is the state this exists to leave, and the second belongs to
    /// a swapchain image rather than to anything create_texture makes.
    ///
    /// **dx12 ignores it, and cannot honour it without emitting a transition it has no list to emit from.**
    /// A D3D12 resource is created in COMMON, which is `general`, so that IS its resting layout — seeding the layout
    /// tracker from this instead makes the tracker name a layout the resource is not in, and the very next barrier
    /// says so: `Barrier layout(D3D12_BARRIER_LAYOUT_COPY_DEST)` against a resource still in COMMON.
    /// Honouring it there means creating the texture and then transitioning it, which is the submit this field exists
    /// to avoid.
    /// See libs/graphics/shaped-graphics/docs/concepts/barriers.md.
    cc::optional<texture_layout> initial_layout = {};

    /// `initial_layout`, or the layout derived from `usage` when it is unset.
    /// Always a real resting layout — never `undefined`, and never `present`.
    [[nodiscard]] texture_layout resolved_initial_layout() const;

    /// Whether the shape contract holds: a concrete format, extents >= 1, mip and sample counts >= 1, and a valid dimension / array / cube / MSAA combination.
    /// The non-asserting counterpart of assert_valid().
    [[nodiscard]] bool is_valid() const;

    /// Why this shape cannot be created on a device without `sg::feature::unaligned_block_compression`, or empty.
    /// A block-compressed format then needs a width and height in whole blocks; `supports_unaligned` lifts that.
    /// Creating one anyway throws rather than asserts, since the size of a texture loaded from a file is the file's;
    /// a loader asks this first, with `ctx.supports(...)`, and pads or refuses the file itself.
    [[nodiscard]] cc::string unaligned_block_error(bool supports_unaligned) const;

    /// Asserts the shape contract one invariant at a time — is_valid says what the contract is.
    /// Runs from raw_texture's constructor, and a backend calls it at the top of its create path so the contract is enforced before any fallible GPU work.
    void assert_valid() const;
};

/// A GPU-resident texture of immutable shape, its `texture_description`.
/// Contents change through command lists; format, extents, mips, layers and samples are fixed at creation.
/// This is the *raw*, general resource — a minimal API over the description, held via `raw_texture_handle`.
/// The typed `texture<Traits>` wrapper (texture.hh) adds shape-checked, concept-gated accessors on top.
///
/// Abstract: a backend subclasses it and owns the GPU resource, reading the description below directly.
class sg::raw_texture : public std::enable_shared_from_this<raw_texture>
{
public:
    virtual ~raw_texture();

    /// The full shape this texture was created with.
    [[nodiscard]] texture_description const& description() const { return _desc; }

    [[nodiscard]] pixel_format format() const { return _desc.format; }
    [[nodiscard]] texture_dimension dimension() const { return _desc.dimension; }
    [[nodiscard]] int width() const { return _desc.width; }
    [[nodiscard]] int height() const { return _desc.height; }
    [[nodiscard]] int depth() const { return _desc.depth; }
    [[nodiscard]] int mip_levels() const { return _desc.mip_levels; }
    [[nodiscard]] int sample_count() const { return _desc.sample_count; }
    [[nodiscard]] texture_usages usage() const { return _desc.usage; }

    // Derived shape queries (see texture_description for the encoding).

    /// Whether this is an array texture (any slice count, including 1).
    [[nodiscard]] bool is_array() const { return _desc.array_layers.has_value(); }

    /// Array slice count — the stored count for an array, else 1 for a non-array texture.
    [[nodiscard]] int array_layers() const { return _desc.array_layers.value_or(1); }

    /// Whether the slices are interpreted as cube faces.
    [[nodiscard]] bool is_cube() const { return _desc.is_cube; }

    /// Whether this texture is multisampled.
    [[nodiscard]] bool is_multisampled() const { return _desc.sample_count > 1; }

    // Re-type this raw texture as a strongly-typed `texture<Traits>` wrapper — one accessor per shape typedef, since the shape cannot be inferred.
    // `as_texture_2d` asserts the runtime shape matches (see texture_traits::matches); `try_as_texture_2d` returns nullopt instead.
    // Equivalent to `texture_2d::from_raw(handle)`, reached straight off the handle.
    // Defined in texture.hh, where the wrapper and the shape typedefs are complete.
    [[nodiscard]] auto as_texture_1d() const;                // -> texture_1d
    [[nodiscard]] auto try_as_texture_1d() const;            // -> cc::optional<texture_1d>
    [[nodiscard]] auto as_texture_2d() const;                // -> texture_2d
    [[nodiscard]] auto try_as_texture_2d() const;            // -> cc::optional<texture_2d>
    [[nodiscard]] auto as_texture_3d() const;                // -> texture_3d
    [[nodiscard]] auto try_as_texture_3d() const;            // -> cc::optional<texture_3d>
    [[nodiscard]] auto as_texture_cube() const;              // -> texture_cube
    [[nodiscard]] auto try_as_texture_cube() const;          // -> cc::optional<texture_cube>
    [[nodiscard]] auto as_texture_1d_array() const;          // -> texture_1d_array
    [[nodiscard]] auto try_as_texture_1d_array() const;      // -> cc::optional<texture_1d_array>
    [[nodiscard]] auto as_texture_2d_array() const;          // -> texture_2d_array
    [[nodiscard]] auto try_as_texture_2d_array() const;      // -> cc::optional<texture_2d_array>
    [[nodiscard]] auto as_texture_cube_array() const;        // -> texture_cube_array
    [[nodiscard]] auto try_as_texture_cube_array() const;    // -> cc::optional<texture_cube_array>
    [[nodiscard]] auto as_texture_2d_ms() const;             // -> texture_2d_ms
    [[nodiscard]] auto try_as_texture_2d_ms() const;         // -> cc::optional<texture_2d_ms>
    [[nodiscard]] auto as_texture_2d_array_ms() const;       // -> texture_2d_array_ms
    [[nodiscard]] auto try_as_texture_2d_array_ms() const;   // -> cc::optional<texture_2d_array_ms>
    [[nodiscard]] auto as_texture_cube_ms() const;           // -> texture_cube_ms
    [[nodiscard]] auto try_as_texture_cube_ms() const;       // -> cc::optional<texture_cube_ms>
    [[nodiscard]] auto as_texture_cube_array_ms() const;     // -> texture_cube_array_ms
    [[nodiscard]] auto try_as_texture_cube_array_ms() const; // -> cc::optional<texture_cube_array_ms>

    /// Register a callback to run once this texture's GPU storage is released *and* its owning epoch has retired.
    /// The feedback point for reclaiming externally-owned backing memory.
    /// Do not assume which thread runs it.
    /// Const because registering a finalizer is a lifetime hook.
    void add_finalizer(cc::unique_function<void()> finalizer) const { _finalizers.push_back(cc::move(finalizer)); }

    /// Names the texture in debuggers and capture tools: PIX, RenderDoc, Nsight, Xcode, a browser's developer tools.
    /// It changes nothing the GPU does, and a backend or a build without a naming API ignores it.
    /// Must not run concurrently with another set_debug_name of this texture; const because a name is not part of its shape.
    /// An expired texture ignores it, and a transient one's name may survive in a capture of whatever reuses its memory.
    virtual void set_debug_name(cc::string_view name) const { (void)name; }

    /// The lifetime scope that created the texture.
    /// Only a persistent one may be the target of ctx.upload, ctx.download or ctx.stream; a transient texture transfers inline, through a command list.
    [[nodiscard]] lifetime_scope scope() const { return _scope; }

    // Cached views — an escape hatch for a backend that keeps the views it makes (webgpu, where a browser frees a view
    // only when its garbage collector runs).
    // The next request makes a fresh view, and a binding group made already keeps the one it was made with.
    // A backend that caches nothing ignores both.

    /// Drop the cached view over `range` read as `dimension` in `format`; undefined means the texture's own format.
    virtual void release_cached_view(texture_view_dimension dimension,
                                     pixel_format format,
                                     subresource_range const& range) const
    {
        (void)dimension;
        (void)format;
        (void)range;
    }

    /// Drop every view cached for this texture, the whole-texture one included.
    virtual void release_cached_views() const {}

    // Expiry — a texture may be marked expired, its storage reclaimed, while handles to it still exist.
    // Naming an expired texture is invalid.

    /// Whether this texture's storage has been reclaimed.
    /// Once true, it never goes back to false.
    [[nodiscard]] bool is_expired() const { return _expired.load(std::memory_order_acquire); }

    /// The negation of is_expired(): the texture still names live storage.
    [[nodiscard]] bool is_valid() const { return !is_expired(); }

    /// Whether a submitted command list froze this texture (`command_list::freeze`): nothing writes it again, and a list
    /// reads it in its frozen layout without tracking it.
    [[nodiscard]] bool is_frozen() const { return _freeze.is_frozen(); }

    /// Where this texture stands on its way to being frozen, for the command lists that freeze and track it.
    [[nodiscard]] impl::freeze_state const& freezing() const { return _freeze; }

    /// Expire the texture now, releasing its GPU storage — deferred until it is no longer in flight.
    /// Idempotent, and const because expiry is a lifetime operation, not a change to the texture's shape.
    void expire() const
    {
        if (!_expired.exchange(true, std::memory_order_acq_rel))
            on_expired();
    }

    /// Test-and-set the one-time flag behind the async-fixup warning; true only for the first caller.
    /// Per texture rather than per process, because a second offending texture is a second thing to fix — and per
    /// texture rather than per occurrence, because a streamed one would otherwise warn every frame.
    [[nodiscard]] bool claim_async_fixup_warning() const
    {
        return !_warned_async_fixup.exchange(true, std::memory_order_relaxed);
    }

    /// Test-and-set the flag behind the stream-wait warning, for the transfer whose completion value is `value`.
    /// True only the first time for that stream, since each one reserves a value above every earlier one.
    /// A high-water mark rather than a bool: a texture streamed every frame would otherwise warn about the first
    /// stream and stay silent about the hundred after it.
    [[nodiscard]] bool claim_stream_wait_warning(u64 value) const
    {
        u64 previous = _warned_stream_wait.load(std::memory_order_relaxed);
        while (previous < value)
            if (_warned_stream_wait.compare_exchange_weak(previous, value, std::memory_order_acq_rel,
                                                          std::memory_order_relaxed))
                return true;
        return false;
    }

    /// Mark the stream whose completion value is `value` as one nobody should be warned about — its wait is what the
    /// caller asked for.
    /// `promote_to_async` is the request; see stream_handle.hh.
    void suppress_stream_wait_warning(u64 value) const { (void)claim_stream_wait_warning(value); }

protected:
    explicit raw_texture(texture_description const& desc);

    /// Backend hook run once from `expire()`, after the texture is marked expired: release the GPU storage.
    /// Backends defer that until the owning epoch retires, and the default has nothing to release.
    virtual void on_expired() const {}

    texture_description _desc;
    mutable cc::vector<cc::unique_function<void()>> _finalizers; // mutable: add_finalizer is const (a lifetime hook)
    mutable std::atomic<bool> _expired = {false};                // mutable: expire() is a const lifetime hook

private:
    // Stamped by the transient scope right after the backend creates the resource, before any handle escapes.
    friend class sg::context_transient_scope;
    mutable lifetime_scope _scope = lifetime_scope::persistent; // mutable: handles are const, and the stamp lands on one
    mutable std::atomic<bool> _warned_async_fixup
        = {false};                                      // mutable: the warning is about the texture, not a change to it
    mutable std::atomic<u64> _warned_stream_wait = {0}; // highest stream value already warned about, or promoted
    impl::freeze_state _freeze;
};

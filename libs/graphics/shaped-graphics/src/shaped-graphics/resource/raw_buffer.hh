#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh> // cc::optional (the try_as_* view factories)
#include <clean-core/function/unique_function.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-graphics/barrier/freeze.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/index_buffer_view.hh>
#include <shaped-graphics/resource/vertex_buffer_view.hh>
#include <shaped-graphics/resource/views.hh>
#include <shaped-graphics/types.hh>

#include <atomic>

/// A GPU-resident buffer of immutable shape — size and usage are fixed at creation, like a span over mutable GPU memory.
/// Contents change through command lists and transfers; only a rebar_buffer adds a mapping the CPU writes through.
/// Size 0 is a valid empty buffer, and the resource is held via `raw_buffer_handle`.
///
/// Abstract: a backend subclasses it and owns the GPU resource, reading and setting the shape metadata below directly.
class sg::raw_buffer : public std::enable_shared_from_this<raw_buffer>
{
public:
    virtual ~raw_buffer();

    /// Size of the buffer's GPU storage in bytes.
    [[nodiscard]] isize size_in_bytes() const { return _size_in_bytes; }

    /// How the buffer may be used (copy source/dest, vertex, index, ...).
    [[nodiscard]] buffer_usages usage() const { return _usage; }

    // Byte-level views onto this buffer — the low-level path.
    // Every factory here addresses in bytes and takes no C++ element type — a `cc::offset_size` range, plus an explicit stride where the view is structured.
    // The buffer's usage must cover the access, which each one asserts.
    //
    // For the element-typed path — `as_readonly_buffer()`, `as_constants_buffer()`, … inferring `T` — wrap the buffer in a `buffer<T>` (buffer.hh).
    // The friction here is deliberate.
    //
    // A view is a subrange, so it can fail its placement rules on an offset or size a caller computed at runtime, which is what each `try_` twin is for.
    // A missing `buffer_usage` flag asserts either way: the usage was chosen at creation, so getting it wrong is a contract bug rather than a runtime condition.
    // The draw-input factories have no `try_` twin, since they can only fail bounds.

    /// Raw constants buffer view over an explicit byte range, returning the erased arm — there is no untyped constants view.
    /// The range must fit, its offset must be 256-byte aligned, and its size must be at most the 64 KiB max CBV.
    [[nodiscard]] raw_buffer_view as_raw_constants_buffer(cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::constants_buffer), "buffer lacks constants_buffer usage");
        assert_constants_range(byte_range);
        return raw_buffer_view{.bound_as = view_class::constants,
                               .shape = view_shape::constants_block,
                               .buffer = shared_from_this(),
                               .offset_in_bytes = byte_range.offset,
                               .size_in_bytes = byte_range.size};
    }

    /// Checked as_raw_constants_buffer — nullopt when the byte range breaks the constants block rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_constants_buffer(cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::constants_buffer), "buffer lacks constants_buffer usage");
        if (!is_valid_constants_range(byte_range))
            return {};
        return as_raw_constants_buffer(byte_range);
    }

    /// A byte-addressed read-only view (SRV, `shape == bytes`) of the whole buffer.
    [[nodiscard]] raw_buffer_view as_raw_readonly() const
    {
        return as_raw_readonly({.offset = 0, .size = _size_in_bytes});
    }

    /// A byte-addressed read-only view of `byte_range` bytes (SRV, `shape == bytes`).
    [[nodiscard]] raw_buffer_view as_raw_readonly(cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readonly_buffer), "buffer lacks readonly_buffer usage");
        assert_storage_range(byte_range);
        return raw_buffer_view{.bound_as = view_class::readonly,
                               .shape = view_shape::bytes,
                               .buffer = shared_from_this(),
                               .offset_in_bytes = byte_range.offset,
                               .size_in_bytes = byte_range.size};
    }

    /// A raw *structured* read-only view (SRV, `shape == structured`) over `byte_range` bytes, with an explicit element `stride_in_bytes`.
    /// `element_count` is `byte_range.size / stride`.
    [[nodiscard]] raw_buffer_view as_raw_readonly(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readonly_buffer), "buffer lacks readonly_buffer usage");
        assert_strided_range(byte_range, stride_in_bytes);
        return raw_buffer_view{.bound_as = view_class::readonly,
                               .shape = view_shape::structured,
                               .buffer = shared_from_this(),
                               .offset_in_bytes = byte_range.offset,
                               .element_count = byte_range.size / stride_in_bytes,
                               .stride_in_bytes = stride_in_bytes};
    }

    /// Checked as_raw_readonly (whole buffer) — nullopt when the size breaks the storage rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_readonly() const
    {
        return try_as_raw_readonly({.offset = 0, .size = _size_in_bytes});
    }

    /// Checked as_raw_readonly — nullopt when the byte range breaks the storage rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_readonly(cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readonly_buffer), "buffer lacks readonly_buffer usage");
        if (!is_valid_storage_range(byte_range))
            return {};
        return as_raw_readonly(byte_range);
    }

    /// Checked structured as_raw_readonly — nullopt when the byte range / stride break the structured rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_readonly(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readonly_buffer), "buffer lacks readonly_buffer usage");
        if (!is_valid_strided_range(byte_range, stride_in_bytes))
            return {};
        return as_raw_readonly(byte_range, stride_in_bytes);
    }

    /// A byte-addressed read-write view (UAV, `shape == bytes`) of the whole buffer.
    [[nodiscard]] raw_buffer_view as_raw_readwrite() const
    {
        return as_raw_readwrite({.offset = 0, .size = _size_in_bytes});
    }

    /// A byte-addressed read-write view of `byte_range` bytes (UAV, `shape == bytes`).
    [[nodiscard]] raw_buffer_view as_raw_readwrite(cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readwrite_buffer), "buffer lacks readwrite_buffer usage");
        assert_storage_range(byte_range);
        return raw_buffer_view{.bound_as = view_class::readwrite,
                               .shape = view_shape::bytes,
                               .buffer = shared_from_this(),
                               .offset_in_bytes = byte_range.offset,
                               .size_in_bytes = byte_range.size};
    }

    /// A raw *structured* read-write view (UAV, `shape == structured`) over `byte_range` bytes, with an explicit element `stride_in_bytes`.
    /// `element_count` is `byte_range.size / stride`.
    [[nodiscard]] raw_buffer_view as_raw_readwrite(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readwrite_buffer), "buffer lacks readwrite_buffer usage");
        assert_strided_range(byte_range, stride_in_bytes);
        return raw_buffer_view{.bound_as = view_class::readwrite,
                               .shape = view_shape::structured,
                               .buffer = shared_from_this(),
                               .offset_in_bytes = byte_range.offset,
                               .element_count = byte_range.size / stride_in_bytes,
                               .stride_in_bytes = stride_in_bytes};
    }

    /// Checked as_raw_readwrite (whole buffer) — nullopt when the size breaks the storage rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_readwrite() const
    {
        return try_as_raw_readwrite({.offset = 0, .size = _size_in_bytes});
    }

    /// Checked as_raw_readwrite — nullopt when the byte range breaks the storage rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_readwrite(cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readwrite_buffer), "buffer lacks readwrite_buffer usage");
        if (!is_valid_storage_range(byte_range))
            return {};
        return as_raw_readwrite(byte_range);
    }

    /// Checked structured as_raw_readwrite — nullopt when the byte range / stride break the structured rules.
    [[nodiscard]] cc::optional<raw_buffer_view> try_as_raw_readwrite(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        CC_ASSERT(_usage.has(buffer_usage::readwrite_buffer), "buffer lacks readwrite_buffer usage");
        if (!is_valid_strided_range(byte_range, stride_in_bytes))
            return {};
        return as_raw_readwrite(byte_range, stride_in_bytes);
    }

    // Draw-input views — a vertex or index buffer bound at draw time.
    // Not shader-visible, so they never go through views.hh or a binding group; bind them via `cmd.raster.bind_vertex_buffers` / `bind_index_buffer`.

    /// Raw vertex buffer view over an explicit byte range, with an explicit per-vertex `stride_in_bytes`.
    /// The stride must match the pipeline's slot.
    [[nodiscard]] vertex_buffer_view as_raw_vertex_buffer(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        CC_ASSERT(_usage.has(buffer_usage::vertex_buffer), "buffer lacks vertex_buffer usage");
        CC_ASSERT(byte_range.offset >= 0 && byte_range.size >= 0 && stride_in_bytes >= 0, "view range / stride must be "
                                                                                          "non-negative");
        CC_ASSERT(byte_range.offset + byte_range.size <= _size_in_bytes, "view range exceeds buffer size");
        return vertex_buffer_view{.buffer = shared_from_this(),
                                  .offset_in_bytes = byte_range.offset,
                                  .size_in_bytes = byte_range.size,
                                  .stride_in_bytes = stride_in_bytes};
    }

    /// The whole buffer as an index buffer of `format` elements.
    [[nodiscard]] index_buffer_view as_index_buffer(index_format format = index_format::uint16) const
    {
        CC_ASSERT(_usage.has(buffer_usage::index_buffer), "buffer lacks index_buffer usage");
        return index_buffer_view{.buffer = shared_from_this(),
                                 .format = format,
                                 .offset_in_bytes = 0,
                                 .size_in_bytes = _size_in_bytes};
    }

    /// Raw index buffer view over an explicit byte range; the index width follows `format`.
    [[nodiscard]] index_buffer_view as_raw_index_buffer(index_format format, cc::offset_size byte_range) const
    {
        CC_ASSERT(_usage.has(buffer_usage::index_buffer), "buffer lacks index_buffer usage");
        CC_ASSERT(byte_range.offset >= 0 && byte_range.size >= 0, "view range must be non-negative");
        CC_ASSERT(byte_range.offset + byte_range.size <= _size_in_bytes, "view range exceeds buffer size");
        return index_buffer_view{.buffer = shared_from_this(),
                                 .format = format,
                                 .offset_in_bytes = byte_range.offset,
                                 .size_in_bytes = byte_range.size};
    }

    // Re-type this raw buffer as a strongly-typed `buffer<T>` wrapper — the typed, element-inferring path.
    // `as_buffer` asserts the byte size is a whole number of `T`; `try_as_buffer` returns nullopt on a trailing partial element.
    // The inverse of `buffer<T>::raw()`, reached straight off the handle, and equivalent to `buffer<T>::from_raw(handle)`.
    // Defined in buffer.hh, where the wrapper is complete.
    template <class T>
    [[nodiscard]] auto as_buffer() const; // -> buffer<T>
    template <class T>
    [[nodiscard]] auto try_as_buffer() const; // -> cc::optional<buffer<T>>

    /// Register a callback to run once this buffer's GPU storage is released *and* its owning epoch has retired.
    /// The feedback point for reclaiming externally-owned backing memory, such as placed resources on a custom allocator.
    /// Do not assume which thread runs it.
    /// Const because registering a finalizer is a lifetime hook, not a change to the buffer's shape.
    void add_finalizer(cc::unique_function<void()> finalizer) const { _finalizers.push_back(cc::move(finalizer)); }

    /// Names the buffer in debuggers and capture tools: PIX, RenderDoc, Nsight, Xcode, a browser's developer tools.
    /// It changes nothing the GPU does, and a backend or a build without a naming API ignores it.
    /// Must not run concurrently with another set_debug_name of this buffer; const because a name is not part of its shape.
    /// An expired buffer ignores it, and a transient one's name may survive in a capture of whatever reuses its memory.
    virtual void set_debug_name(cc::string_view name) const { (void)name; }

    /// The lifetime scope that created the buffer.
    /// Only a persistent one may be the target of ctx.upload, ctx.download or ctx.stream; a transient buffer transfers inline, through a command list.
    [[nodiscard]] lifetime_scope scope() const { return _scope; }

    // Expiry — a buffer may be marked expired, its storage reclaimed, while handles to it still exist.
    // Naming an expired buffer in a transfer or a binding is invalid.

    /// Whether this buffer's storage has been reclaimed.
    /// Once true, it never goes back to false.
    [[nodiscard]] bool is_expired() const { return _expired.load(std::memory_order_acquire); }

    /// The negation of is_expired(): the buffer still names live storage.
    [[nodiscard]] bool is_valid() const { return !is_expired(); }

    /// Whether a submitted command list froze this buffer (`command_list::freeze`): nothing writes it again, and a list
    /// reads it without tracking it.
    [[nodiscard]] bool is_frozen() const { return _freeze.is_frozen(); }

    /// Where this buffer stands on its way to being frozen, for the command lists that freeze and track it.
    [[nodiscard]] impl::freeze_state const& freezing() const { return _freeze; }

    /// Expire the buffer now, releasing its GPU storage — deferred until it is no longer in flight.
    /// Idempotent, and const because expiry is a lifetime operation, not a change to the buffer's shape.
    void expire() const
    {
        if (!_expired.exchange(true, std::memory_order_acq_rel))
            on_expired();
    }

protected:
    raw_buffer(isize size_in_bytes, buffer_usages usage);

    /// Backend hook run once from `expire()`, after the buffer is marked expired: release the GPU storage.
    /// Backends defer that until the owning epoch retires, and the default has nothing to release.
    virtual void on_expired() const {}

    // Range validation comes in pairs: an `is_valid_*` predicate, which the `try_` factories test, and an `assert_*` counterpart.
    // The counterpart reports the same contract one invariant at a time, which is what the asserting factories want.
    // Same split as `texture_description::is_valid` / `assert_valid` — keep the two in step.

    /// Whether a byte range fits the buffer: non-negative, and within bounds.
    /// Non-asserting twin of assert_byte_range.
    [[nodiscard]] bool is_valid_byte_range(cc::offset_size byte_range) const
    {
        return byte_range.offset >= 0 && byte_range.size >= 0 && byte_range.offset + byte_range.size <= _size_in_bytes;
    }

    /// Bounds-checks a byte range against the buffer size (non-negative, within bounds).
    void assert_byte_range(cc::offset_size byte_range) const
    {
        CC_ASSERT(byte_range.offset >= 0 && byte_range.size >= 0, "view range must be non-negative");
        CC_ASSERT(byte_range.offset + byte_range.size <= _size_in_bytes, "view range exceeds buffer size");
    }

    /// Whether a byte range is a legal shader-facing storage view (see assert_storage_range).
    [[nodiscard]] bool is_valid_storage_range(cc::offset_size byte_range) const
    {
        return is_valid_byte_range(byte_range) && byte_range.offset % storage_buffer_offset_alignment == 0
            && byte_range.size % storage_buffer_size_alignment == 0;
    }

    /// Whether a byte range + stride is a legal structured storage view (see assert_strided_range).
    [[nodiscard]] bool is_valid_strided_range(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        return stride_in_bytes > 0 && is_valid_storage_range(byte_range) && byte_range.size % stride_in_bytes == 0
            && byte_range.offset % stride_in_bytes == 0;
    }

    /// Whether a byte range is a legal constants block view (see assert_constants_range).
    [[nodiscard]] bool is_valid_constants_range(cc::offset_size byte_range) const
    {
        return is_valid_byte_range(byte_range) && byte_range.offset % constants_buffer_offset_alignment == 0
            && byte_range.size <= max_constants_buffer_size;
    }

    /// Checks the constants block rules: in bounds, a 256-byte-aligned offset, and at most the 64 KiB max CBV size.
    void assert_constants_range(cc::offset_size byte_range) const
    {
        CC_ASSERT(byte_range.offset % constants_buffer_offset_alignment == 0, "constants block offset must be 256-byte "
                                                                              "aligned");
        assert_byte_range(byte_range);
        CC_ASSERT(byte_range.size <= max_constants_buffer_size, "constants range exceeds the 64 KiB max CBV size");
    }

    /// Bounds-checks a shader-facing storage (readonly / readwrite) view range: in bounds, a 256-byte-aligned offset, and a size that is a whole number of 4-byte words.
    /// `storage_buffer_offset_alignment` says why those are the portable floors.
    void assert_storage_range(cc::offset_size byte_range) const
    {
        assert_byte_range(byte_range);
        CC_ASSERT(byte_range.offset % storage_buffer_offset_alignment == 0, "storage view offset must be 256-byte "
                                                                            "aligned (WebGPU; some Vulkan hardware)");
        CC_ASSERT(byte_range.size % storage_buffer_size_alignment == 0, "storage view size must be a multiple of 4 "
                                                                        "bytes (WebGPU)");
    }

    /// Bounds-checks a strided storage view range: the storage rules above, a positive stride, and both size and offset a whole number of elements.
    /// The offset must *also* be stride-aligned, because a structured SRV/UAV addresses by element index — D3D12 computes `FirstElement = offset / stride`.
    /// An arbitrary byte offset into a heterogeneous buffer needs a raw view instead.
    void assert_strided_range(cc::offset_size byte_range, isize stride_in_bytes) const
    {
        CC_ASSERT(stride_in_bytes > 0, "structured view stride must be positive");
        assert_storage_range(byte_range);
        CC_ASSERT(byte_range.size % stride_in_bytes == 0, "structured view size must be a whole number of elements");
        CC_ASSERT(byte_range.offset % stride_in_bytes == 0, "structured view offset must be stride-aligned (a "
                                                            "structured SRV/UAV addresses by element index; use a raw "
                                                            "view for an arbitrary byte offset)");
    }

public:
    /// Test-and-set the flag behind the stream-wait warning, for the transfer whose completion value is `value`.
    /// True only the first time for that stream, since each one reserves a value above every earlier one.
    /// A high-water mark rather than a bool: a buffer streamed every frame would otherwise warn about the first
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
    isize _size_in_bytes = 0;
    buffer_usages _usage = {};
    mutable cc::vector<cc::unique_function<void()>> _finalizers; // mutable: add_finalizer is const (a lifetime hook)
    mutable std::atomic<bool> _expired = {false};                // mutable: expire() is a const lifetime hook

private:
    // Stamped by the transient scope right after the backend creates the resource, before any handle escapes.
    friend class sg::context_transient_scope;
    mutable lifetime_scope _scope = lifetime_scope::persistent; // mutable: handles are const, and the stamp lands on one
    mutable std::atomic<u64> _warned_stream_wait = {0}; // highest stream value already warned about, or promoted
    impl::freeze_state _freeze;
};

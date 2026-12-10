#pragma once

#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh> // cc::memcpy, cc::move
#include <clean-core/container/span.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/buffer.hh>

#include <type_traits>

/// What a backend hands back for a rebar_buffer: the buffer, and where the CPU writes it.
/// `mapped` stays valid while `buffer` names live storage, and is null for an empty buffer.
struct sg::rebar_allocation
{
    raw_buffer_handle buffer = nullptr;
    byte* mapped = nullptr;
};

/// A `buffer<T>` in device memory the CPU writes in place, through a mapping that lasts the buffer's life.
/// Needs `sg::feature::rebar`; `ctx.persistent.create_rebar_buffer<T>(count, usage)` creates one.
/// The GPU reads it as fast as any device-local buffer, and no copy carries the bytes over.
///
/// **Nothing orders a write against the GPU.**
/// A write must complete before the submit of any command list that reads its range, and recording the list earlier is fine.
/// Overwriting a range a submitted list may still read is a race that no barrier and no validation layer reports:
/// give each epoch in flight a range of its own.
/// Writes from several threads are safe on disjoint ranges.
///
/// **The CPU never reads it**: the memory is uncached and write-combined, so a read crosses the bus, many times slower than a write.
/// That is why `write` is the whole surface, and why it takes a span — one copy from data assembled in ordinary memory.
/// Write combining merges a run of stores into whole cache lines, so a large sequential write is the fast one;
/// small writes scattered over the buffer each pay a bus transaction of their own.
///
/// It counts against the device's local memory like any device-local buffer.
/// A value type: copying is a cheap handle copy.
template <class T>
class sg::rebar_buffer
{
    static_assert(std::is_trivially_copyable_v<T>,
                  "rebar_buffer<T>: the element type must be trivially copyable (raw GPU bytes)");

public:
    using element_type = T;

    rebar_buffer() = default;

    /// The buffer the GPU reads, for every view factory `buffer<T>` has.
    [[nodiscard]] buffer<T> const& as_buffer() const { return _buffer; }

    [[nodiscard]] raw_buffer_handle const& raw() const { return _buffer.raw(); }
    [[nodiscard]] isize size_in_bytes() const { return _buffer.size_in_bytes(); }
    [[nodiscard]] isize element_count() const { return _buffer.element_count(); }

    /// Stores `elements` at element `element_offset` onward, as one copy.
    /// The range must lie inside the buffer, and a non-empty write needs the buffer unexpired.
    void write(isize element_offset, cc::span<T const> elements) const
    {
        CC_ASSERT(element_offset >= 0 && element_offset + elements.size() <= element_count(), "rebar_buffer::write: "
                                                                                              "range exceeds the "
                                                                                              "buffer");
        if (elements.empty())
            return;
        CC_ASSERT(_buffer.raw()->is_valid(), "rebar_buffer::write: the buffer has expired");
        cc::memcpy(_mapped + element_offset * isize(sizeof(T)), elements.data(),
                   size_t(elements.size() * isize(sizeof(T))));
    }

private:
    friend class context_persistent_scope;
    rebar_buffer(buffer<T> gpu_buffer, byte* mapped) : _buffer(cc::move(gpu_buffer)), _mapped(mapped) {}

    buffer<T> _buffer;
    byte* _mapped = nullptr;
};

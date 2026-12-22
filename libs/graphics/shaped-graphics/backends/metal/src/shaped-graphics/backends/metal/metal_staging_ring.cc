#include "metal_staging_ring.hh"

#include <clean-core/common/utility.hh>
#include <clean-core/record/log.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics/context/metrics.hh>

namespace sg::backend::metal
{
namespace
{
/// Every reservation starts here, which is what keeps a copy's source and destination offsets legal on every device.
/// 256 is the strictest of the alignments Metal asks for across buffer and texture copies, so one constant covers both
/// rather than the ring having to know what it is staging for.
constexpr isize k_reservation_alignment = 256;

/// The resource options both rings and their overflow buffers are made with.
/// Shared rather than private: this is the one place sg does want CPU-visible storage, and it is the whole reason the
/// ring exists.
constexpr MTL::ResourceOptions k_staging_options
    = MTL::ResourceStorageModeShared | MTL::ResourceHazardTrackingModeUntracked;

[[nodiscard]] u64 align_up(u64 value, u64 alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}
} // namespace

metal_staging_ring::~metal_staging_ring()
{
    shutdown();
}

cc::result<cc::unit> metal_staging_ring::create(MTL::Device* device,
                                                isize capacity_in_bytes,
                                                cc::string_view label,
                                                cc::string_view kind)
{
    CC_ASSERT(_buffer == nullptr, "a staging ring is created once");
    CC_ASSERT(capacity_in_bytes > 0, "a staging ring needs a positive capacity");

    _device = device;
    _buffer = device->newBuffer(NS::UInteger(capacity_in_bytes), k_staging_options);
    if (_buffer == nullptr)
        return cc::error(cc::format("the metal device refused a {} byte staging ring", capacity_in_bytes));

    _buffer->setLabel(ns_string(label));
    _capacity = capacity_in_bytes;
    _kind = kind;
    _state.lock(
        [](ring_state& s)
        {
            s = {};
            s.open_copies = cc::make_shared<cc::atomic<int>>(0);
        });
    return cc::unit{};
}

cc::result<MTL::Buffer*> metal_staging_ring::replace_storage(isize capacity_in_bytes)
{
    CC_ASSERT(_buffer != nullptr, "only a created staging ring has storage to replace");
    CC_ASSERT(capacity_in_bytes > 0, "a staging ring needs a positive capacity");

    auto* const buffer = _device->newBuffer(NS::UInteger(capacity_in_bytes), k_staging_options);
    if (buffer == nullptr)
        return cc::error(cc::format("the metal device refused a {} byte staging ring", capacity_in_bytes));
    buffer->setLabel(_buffer->label());

    auto* const previous = cc::exchange(_buffer, buffer);
    _capacity = capacity_in_bytes;
    _state.lock(
        [](ring_state& s)
        {
            // Copies still owing hold their own count, and nothing of theirs lies in the new storage.
            s = {.completed_epoch = s.completed_epoch};
            s.open_copies = cc::make_shared<cc::atomic<int>>(0);
        });
    return previous;
}

metal_staging_ring::reservation metal_staging_ring::reserve(isize size)
{
    CC_ASSERT(_buffer != nullptr, "the staging ring has no storage");
    CC_ASSERT(size >= 0, "a reservation must be non-negative");

    auto const capacity = u64(_capacity);
    auto const from_ring = _state.lock(
        [&](ring_state& s) -> cc::optional<isize>
        {
            if (u64(size) > capacity)
                return {}; // larger than the whole ring: no reclaim makes this fit

            // A checkpoint held back by a copy that has since drained is freed here rather than at the next retire,
            // which may never come — an epoch is told about its completion once.
            reclaim(s);

            auto start = align_up(s.next_pos, u64(k_reservation_alignment));

            // A reservation is one contiguous span, so one that would straddle the seam skips to it instead.
            // The skipped tail is still charged against the cursor below, which is what keeps the fullness test honest.
            if (start % capacity + u64(size) > capacity)
                start = (start / capacity + 1) * capacity;

            auto const end = start + u64(size);
            if (end - s.freed_pos > capacity)
                return {}; // the space is still held by epochs that have not retired

            s.next_pos = end;
            return isize(start % capacity);
        });

    if (from_ring.has_value())
        return {.buffer = _buffer, .offset = from_ring.value(), .size = size};

    // **Correct but slow, and the caller is told so** — the same thing dx12's rings warn about, at the same rate.
    // Once per epoch rather than once per reservation: a frame that overflows once usually overflows many times, and
    // the useful signal is that it happened at all.
    auto const warn = _state.lock(
        [](ring_state& s)
        {
            if (s.warned_this_epoch)
                return false;
            s.warned_this_epoch = true;
            return true;
        });
    if (warn)
        CC_LOG_WARNING("an inline {} of {} bytes did not fit the {}-byte {} ring, so it was staged in a one-off "
                       "allocation — correct but slow. Raise {} past the peak an epoch needs",
                       _kind, size, _capacity, _kind,
                       _kind == "upload" ? "ctx.upload.set_inline_budget" : "ctx.download.set_budget");

    // No room, so this transfer gets storage of its own rather than an error.
    // A single transfer larger than the whole ring lands here too, and is perfectly legitimate.
    if (_totals != nullptr)
        _totals->add(sg::stat::bytes_inline_overflow, size);
    auto* const dedicated = _device->newBuffer(NS::UInteger(size > 0 ? size : 1), k_staging_options);
    if (dedicated == nullptr)
        return {}; // an invalid reservation: the caller's transfer fails rather than the process
    dedicated->setLabel(ns_string("sg staging overflow"));

    return {.buffer = dedicated, .offset = 0, .size = size, .owned = dedicated};
}

cc::shared_ptr<cc::atomic<int>> metal_staging_ring::account_pending_copy()
{
    return _state.lock(
        [](ring_state& s)
        {
            s.open_copies->fetch_add(1, std::memory_order_acq_rel);
            return s.open_copies;
        });
}

void metal_staging_ring::on_epoch_advance(sg::epoch closed)
{
    _state.lock(
        [&](ring_state& s)
        {
            s.checkpoints.push_back({closed, s.next_pos, cc::move(s.open_copies)});
            s.open_copies = cc::make_shared<cc::atomic<int>>(0);
            s.warned_this_epoch = false;
        });
}

void metal_staging_ring::on_epochs_completed(sg::epoch completed)
{
    _state.lock(
        [&](ring_state& s)
        {
            s.completed_epoch = cc::max(s.completed_epoch, u64(completed));
            reclaim(s);
        });
}

void metal_staging_ring::reclaim(ring_state& s)
{
    while (!s.checkpoints.empty())
    {
        auto const& cp = s.checkpoints.front();
        if (u64(cp.epoch_id) > s.completed_epoch)
            break;
        if (cp.outstanding != nullptr && cp.outstanding->load(std::memory_order_acquire) != 0)
            break; // a download still owes a copy out of these bytes, whatever the fence says

        s.freed_pos = cp.end_pos; // checkpoints are monotonic in epoch and in end_pos
        (void)s.checkpoints.pop_front();
    }
}

metal_staging_ring::debug_cursors metal_staging_ring::debug_cursor_state()
{
    return _state.lock(
        [](ring_state& s)
        { return debug_cursors{.next_pos = s.next_pos, .freed_pos = s.freed_pos, .checkpoints = s.checkpoints.size()}; });
}

void metal_staging_ring::shutdown()
{
    if (_buffer == nullptr)
        return;

    // Released directly rather than deferred: the context drains the GPU before it shuts its rings down, so nothing in
    // flight still names these bytes.
    _buffer->release();
    _buffer = nullptr;
    _device = nullptr;
    _capacity = 0;
    _state.lock(
        [](ring_state& s)
        {
            s = {};
            s.open_copies = cc::make_shared<cc::atomic<int>>(0);
        });
}
} // namespace sg::backend::metal

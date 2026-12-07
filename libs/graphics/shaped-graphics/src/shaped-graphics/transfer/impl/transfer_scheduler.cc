#include <clean-core/algorithm/sort.hh>
#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <shaped-graphics/transfer/impl/transfer_scheduler.hh>

namespace sg::impl
{
void transfer_scheduler::set_stream_ratio(float ratio)
{
    CC_ASSERT(ratio >= 0.0f && ratio <= 1.0f, "stream ratio must be in [0, 1]");
    _stream_ratio = ratio;
}

void transfer_scheduler::set_aging_factor(float per_second)
{
    CC_ASSERT(per_second >= 0.0f, "aging factor must be non-negative");
    _aging_factor = per_second;
}

void transfer_scheduler::set_window_bytes(isize bytes)
{
    CC_ASSERT(bytes > 0, "window size must be positive");
    _window_bytes = bytes;
}

void transfer_scheduler::begin_window()
{
    // Owed bandwidth is what decides, so an idle stream never costs async a window and a starved one gets a whole
    // window rather than a fraction too small to be useful.
    _window_primary = _stream_deficit > 0 ? transfer_flavor::streaming : transfer_flavor::async;
}

void transfer_scheduler::on_window_submitted(isize async_bytes, isize stream_bytes)
{
    CC_ASSERT(async_bytes >= 0 && stream_bytes >= 0, "window byte counts must be non-negative");

    CC_ASSERT(_window_bytes > 0, "set_window_bytes must be called before the first window is submitted — the "
                                 "deficit bound depends on it, and without it credit accumulates unbounded");

    isize const total = async_bytes + stream_bytes;
    _stream_deficit += isize(double(_stream_ratio) * double(total)) - stream_bytes;

    // A long stretch with no streaming work must not bank credit it would then spend all at once.
    // One window's worth is the natural bound: enough to guarantee the next window, never more.
    _stream_deficit = cc::clamp(_stream_deficit, -_window_bytes, _window_bytes);
}

cc::optional<isize> transfer_scheduler::pick_next(cc::span<transfer_candidate const> candidates) const
{
    if (candidates.empty())
        return {};

    transfer_flavor const other
        = _window_primary == transfer_flavor::async ? transfer_flavor::streaming : transfer_flavor::async;

    // Each family's head, the job of it submitted first, found by sorting once rather than by comparing every pair:
    // pairwise, a pick of thousands of queued jobs took long enough to stall every list waiting on a copy.
    // An INELIGIBLE head still blocks its family, which is what keeps same-destination transfers composing.
    _by_family.clear_resize_to_uninitialized(candidates.size());
    for (isize i = 0; i < candidates.size(); ++i)
        _by_family[i] = i;
    cc::sort(_by_family,
             [&](isize a, isize b)
             {
                 return candidates[a].family != candidates[b].family ? candidates[a].family < candidates[b].family
                                                                     : candidates[a].sequence < candidates[b].sequence;
             });
    _heads.clear_resize_to_filled(candidates.size(), false);
    for (isize k = 0; k < _by_family.size(); ++k)
        _heads[_by_family[k]] = k == 0 || candidates[_by_family[k]].family != candidates[_by_family[k - 1]].family;

    if (auto const primary = pick_of_flavor(candidates, _heads, _window_primary); primary.has_value())
        return primary;
    return pick_of_flavor(candidates, _heads, other);
}

cc::optional<isize> transfer_scheduler::pick_of_flavor(cc::span<transfer_candidate const> candidates,
                                                       cc::span<bool const> heads,
                                                       transfer_flavor flavor) const
{
    // Linear, because aging makes an effective priority change continuously and any sorted structure goes stale.
    // One scan per window is nothing next to the memcpy and the GPU copy the window then performs.
    cc::optional<isize> best;
    float best_effective = 0.0f;
    for (isize i = 0; i < candidates.size(); ++i)
    {
        if (!candidates[i].eligible || candidates[i].flavor != flavor || !heads[i])
            continue;

        if (flavor == transfer_flavor::async) // FIFO: async carries the strong guarantee and has no priority
        {
            if (!best.has_value() || candidates[i].sequence < candidates[best.value()].sequence)
                best = i;
            continue;
        }

        // Highest effective priority, ties broken by submission order.
        // FIFO within a tier and not round-robin, because a stream is only worth anything once it COMPLETES:
        // ten half-finished textures are worth nothing, five finished ones are worth five.
        float const effective = float(candidates[i].priority) + _aging_factor * candidates[i].age_seconds;
        if (!best.has_value() || effective > best_effective
            || (effective == best_effective && candidates[i].sequence < candidates[best.value()].sequence))
        {
            best = i;
            best_effective = effective;
        }
    }
    return best;
}
} // namespace sg::impl

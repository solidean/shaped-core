#pragma once

#include <shaped-graphics/barrier/resource_access.hh>
#include <shaped-graphics/fwd.hh>

#include <atomic>

/// Where a resource stands on its way to being frozen, which `command_list::freeze` declares and its submit completes.
/// The stage and the layout share one word, so a reader never sees a frozen stage with the layout of an earlier one.
/// A backend reads it on every access it tracks, so it is one load and nothing more.
class sg::impl::freeze_state
{
public:
    /// Whether the list that froze the resource is submitted.
    /// From then on every write to it is ordered before any list recorded later, which reads it without tracking.
    [[nodiscard]] bool is_frozen() const { return stage_of(_word.load(std::memory_order_acquire)) == stage::frozen; }

    /// Whether a list froze it, submitted or not: from then on no list may write it.
    [[nodiscard]] bool is_declared() const { return stage_of(_word.load(std::memory_order_acquire)) != stage::thawed; }

    /// The layout a frozen texture is read in; meaningless unless `is_declared()`.
    [[nodiscard]] texture_layout layout() const { return layout_of(_word.load(std::memory_order_acquire)); }

    /// Declares the freeze in `layout`, and answers false when one was declared before.
    [[nodiscard]] bool declare(texture_layout layout) const
    {
        auto expected = u32(stage::thawed);
        return _word.compare_exchange_strong(expected, (u32(layout) << 8) | u32(stage::declared),
                                             std::memory_order_acq_rel);
    }

    /// The declaring list is in its queue's order: every list recorded from here on finds the resource frozen.
    void complete() const { _word.fetch_or(u32(stage::frozen), std::memory_order_release); }

    /// The declaring list was dropped, so the resource is as it was before the freeze.
    void cancel() const { _word.store(u32(stage::thawed), std::memory_order_release); }

private:
    // `frozen` sets the bit above `declared`, which is what lets `complete` be one fetch_or.
    enum class stage : u32
    {
        thawed = 0,
        declared = 1,
        frozen = 3,
    };
    [[nodiscard]] static stage stage_of(u32 word) { return stage(word & 0xFF); }
    [[nodiscard]] static texture_layout layout_of(u32 word) { return texture_layout(word >> 8); }

    mutable std::atomic<u32> _word = {0}; // mutable: a freeze is recorded through a const handle
};

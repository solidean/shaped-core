#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/record/chunk.hh>
#include <clean-core/record/event_view.hh>
#include <nexus/impl/run_capture.hh>
#include <nexus/tests/export/runner_report.hh>
#include <nexus/tests/logs.hh>

using namespace cc::primitive_defines;

namespace
{
/// Scopes under a millisecond and stat lanes under a tenth of a second come first, coarsening fourfold a round until it fits.
constexpr auto log_compaction = cc::rec::compaction_options{
    .min_scope_secs = 1e-3,
    .stat_window_secs = 0.1,
    .growth = 4,
};

/// The least a compaction releases.
/// A larger recording waits for as much as its own size, so compacting it over and over stays cheap, but never past a quarter of the budget.
constexpr isize min_release_bytes = 16 << 20;

[[nodiscard]] isize release_threshold(isize compacted_bytes, isize budget_bytes)
{
    return cc::min(cc::max(min_release_bytes, compacted_bytes), budget_bytes / 4);
}
} // namespace

cc::rec::recording nx::impl::compacted_for_logs(cc::rec::recording const& r, isize target_bytes)
{
    auto const kept = r.with_sampling_thinned(nx::impl::recorded_sample_interval_secs)
                          .filtered(
                              [](cc::rec::chunk_view const&, cc::rec::event_view const& e)
                              {
                                  if (e.kind() != cc::rec::event_kind::log || e.level() < cc::rec::level::warning)
                                      return true;
                                  return !nx::impl::is_allowed_everywhere(
                                      e.level(), e.domain()->name(), e.payload.empty() ? e.name() : e.payload_as_text());
                              });
    auto options = log_compaction;
    options.target_bytes = target_bytes;
    return kept.compacted(options);
}

void nx::impl::run_capture::start(bool compacts_while_running, isize budget_bytes)
{
    _compacted = {};
    _held.clear();
    _held_by_chunk.clear();
    _held_chunk_bytes = 0;
    _compacts = compacts_while_running;
    _budget_bytes = budget_bytes;
    _compact_at = release_threshold(0, budget_bytes);
}

cc::rec::recording nx::impl::run_capture::take()
{
    auto taken = take_joined();
    start(_compacts, _budget_bytes);
    return taken;
}

cc::rec::recording nx::impl::run_capture::take_joined()
{
    auto joined = cc::move(_compacted);
    _compacted = {};
    for (auto& b : _held)
        joined.append_block(cc::move(b));
    _held.clear();
    _held_by_chunk.clear();
    _held_chunk_bytes = 0;
    return joined;
}

void nx::impl::run_capture::on_chunk(cc::rec::chunk_view const& view)
{
    if (view.bytes.empty())
        return;

    if (auto const* const index = _held_by_chunk.get_ptr(view.source); view.source != nullptr && index != nullptr)
    {
        auto& b = _held[*index];
        auto const from = u32(view.bytes.data() - view.source->data);
        CC_ASSERT(from == b.to, "a chunk's slices must arrive in order and without a gap");
        b.to = from + u32(view.bytes.size());
        b.seal_cycles = view.seal_cycles;
        b.seal_wall_secs = view.seal_wall_secs;
        if (b.thread_name != view.thread.name)
            b.thread_name = cc::string(view.thread.name);
        return;
    }

    auto captured = cc::rec::recording();
    captured.append(view);
    _held.push_back(captured.blocks()[0]);
    if (view.source == nullptr)
        return;

    _held_by_chunk[view.source] = _held.size() - 1;
    _held_chunk_bytes += isize(view.source->capacity);
    // Here too, since one batch over a fast producer can hold many chunks.
    compact_if_due();
}

void nx::impl::run_capture::on_batch_end()
{
    // A batch ends whether or not anything arrived, so producers all waiting for a chunk still get theirs back.
    compact_if_due();
}

void nx::impl::run_capture::compact_if_due()
{
    if (!_compacts || _held_chunk_bytes < _compact_at)
        return;

    // Only a sealed chunk goes back to the recorder: a live one is its thread's, whoever else lets go of it.
    auto releasable = isize(0);
    for (auto const& b : _held)
        if (b.source && b.source->is_sealed.load(cc::memory_order_acquire))
            releasable += isize(b.source->capacity);
    if (releasable < _compact_at)
        return;

    // The compacted recording owns its bytes, so it refers to no chunk.
    // It is the heap's then rather than the recorder's, and the target is what bounds it there.
    _compacted = compacted_for_logs(take_joined(), _budget_bytes / 8);
    _compact_at = release_threshold(_compacted.total_bytes(), _budget_bytes);
}

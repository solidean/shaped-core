#pragma once

#include <clean-core/container/map.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/record/fwd.hh>
#include <clean-core/record/listener.hh>
#include <clean-core/record/recording.hh>
#include <nexus/fwd.hh>

// The whole-run capture behind `--rec` and `--log-rec`.

namespace nx::impl
{
/// `r` as a run keeps it with its logs: a sample per thread per half second, no warning or error a binary-wide allowance allows, and compacted.
/// It coarsens until it fits `target_bytes`, or as close to it as what never folds allows: logs, values and marks.
[[nodiscard]] cc::rec::recording compacted_for_logs(cc::rec::recording const& r, isize target_bytes);

/// What the recording written beside a run's logs is compacted to, before it is compressed.
inline constexpr isize log_recording_bytes = 1 << 20;

/// Keeps everything recorded while it is registered.
///
/// With `compacts_while_running` it compacts as it goes, so the chunks it holds return to the recorder before its budget runs out.
/// Without, it holds every chunk until `take`.
struct run_capture final : cc::rec::listener
{
    /// Empties the capture; only while it is not registered.
    /// `budget_bytes` is the recorder's, which every chunk held counts against.
    void start(bool compacts_while_running, isize budget_bytes);

    /// What was captured, leaving the capture empty; only once it is unregistered.
    [[nodiscard]] cc::rec::recording take();

    void on_chunk(cc::rec::chunk_view const& view) override;
    void on_batch_end() override;
    [[nodiscard]] cc::string_view listener_name() const override { return "nexus run capture"; }

private:
    /// The compacted part and the held chunks as one recording, leaving both empty.
    [[nodiscard]] cc::rec::recording take_joined();
    void compact_if_due();

    /// What compactions left, which refers to no chunk.
    cc::rec::recording _compacted;
    bool _compacts = false;
    isize _budget_bytes = 0;

    /// What arrived since, one block per chunk: the recorder hands a chunk over in slices, a pass each.
    /// Compaction folds nothing across two blocks, so a block per slice would leave it next to nothing to fold.
    cc::vector<cc::rec::recorded_block> _held;
    cc::map<cc::rec::chunk const*, isize> _held_by_chunk;
    /// Each chunk counts whole, since holding any of its bytes pins all of it.
    isize _held_chunk_bytes = 0;
    /// How many bytes of chunks a compaction must release to be worth running.
    isize _compact_at = 0;
};
} // namespace nx::impl

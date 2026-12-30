#pragma once

#include <clean-core/container/ringbuffer.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/metal/fwd.hh>
#include <shaped-graphics/backends/metal/metal_common.hh>
#include <shaped-graphics/fwd.hh>

/// The order of everything put on the direct queue, held on the CPU while its head waits for a stream.
///
/// **A wait for a stream must never reach an MTL4 queue.**
/// The GPU's watchdog ends any queue wait after about 4 s, and what waited then runs as if the stream had landed.
/// A stream lasts as long as its source does, so the work behind one is committed only once it has ended.
///
/// Held work keeps its order, and everything after it is held too, which is what a queue wait would do.
/// Every commit, wait, signal and present on the direct queue goes through `run`; one that does not overtakes held work.
///
/// Safe from any thread.
/// An operation runs under this object's lock, so it must not reach back into it.
class sg::backend::metal::metal_direct_queue
{
public:
    /// Runs `operation` now, or after everything held.
    void run(cc::unique_function<void()> operation);

    /// Holds back whatever is run from here on until `timeline` reaches `value`.
    /// `release_reached` must be called once it has; the timeline must outlive the hold.
    void hold_until(MTL::SharedEvent* timeline, u64 value);

    /// Runs held work, in order, up to the first wait whose value has not been reached.
    void release_reached();

    [[nodiscard]] bool is_holding();

private:
    /// A wait where `timeline` is set, an operation otherwise.
    struct entry
    {
        MTL::SharedEvent* timeline = nullptr;
        u64 value = 0;
        cc::unique_function<void()> operation;
    };

    cc::mutex<cc::ringbuffer<entry>> _held;
};

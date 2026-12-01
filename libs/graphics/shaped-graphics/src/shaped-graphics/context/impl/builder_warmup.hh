#pragma once

#include <clean-core/function/unique_function.hh>
#include <clean-core/thread/mutex.hh>
#include <clean-core/thread/native_thread.hh>
#include <shaped-graphics/types.hh>

#include <atomic>

/// The part of the BVH builder's warm-up (sg::builder_warmup) every backend shares: whether it runs, and its thread.
/// What it records is the backend's own.

namespace sg
{
/// Whether a context on `adapter` warms its BVH builder up, from `configured` and `SC_SG_AS_WARMUP` (`on` or `off`).
/// Never on a software adapter, without hardware ray tracing, or without threads, where the warm-up would be the very stall it moves.
/// The variable overrides `automatic` alone; any other value is ignored with a warning.
/// Read when a context is created.
[[nodiscard]] bool wants_builder_warmup(builder_warmup configured, adapter_info const& adapter, bool hardware_ray_tracing);
} // namespace sg

namespace sg::impl
{
class builder_warmup_thread;
} // namespace sg::impl

/// The warm-up's thread: started at most once, from whichever thread asks first, and joined by its owner.
/// The owning context joins it before it takes the device lifecycle lock to shut down, since the body records on its device.
class sg::impl::builder_warmup_thread
{
public:
    builder_warmup_thread() = default;
    builder_warmup_thread(builder_warmup_thread const&) = delete;
    builder_warmup_thread& operator=(builder_warmup_thread const&) = delete;
    ~builder_warmup_thread() { join(); }

    /// Settled once, at creation, before any other thread can reach `start`.
    void set_wanted(bool wanted) { _wanted = wanted; }

    /// Starts `body` on a thread of its own, unless the warm-up is not wanted or was started before.
    void start(cc::unique_function<void()> body);

    /// Waits for the body to return; a no-op where it never started or was joined already.
    void join();

    [[nodiscard]] bool is_started() const { return _started.load(); }

private:
    bool _wanted = false;
    std::atomic<bool> _started = false;
    cc::mutex<cc::native_thread> _thread;
};

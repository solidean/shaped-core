#pragma once

#include <shaped-graphics/fwd.hh>

// Keeping driver calls that deadlock against pending wait-before-signal clear of it, across every backend.
//
// This exists for driver bugs, not for anything sg's own design requires.
// NVIDIA's vkCreateDevice waits for the GPU to go idle while holding a lock that every way of signalling needs.
// A queue already waiting on a value nobody has submitted a signal for can then never go idle, and the process deadlocks
// in the kernel: docs/bugs-external/nvidia-device-create-vs-pending-wait-deadlock reproduces it with nothing of ours.
// AMD's proprietary driver deadlocks the same way in vkCreateInstance, against a queued wait that has work behind it,
// and that wait may be a D3D12 queue's as well as a Vulkan one's:
// docs/bugs-external/amd-vulkan-instance-create-hangs-beside-pending-wait reproduces both.
//
// sg makes such waits routinely, on dx12 and vulkan alike.
// An async transfer reserves its completion value at enqueue, and a later submission — a command list, or the other
// transfer actor — waits on it before the actor that owns it has submitted the copy that signals it.
// So each completion timeline carries a forward_wait_state, every submission that waits on one says so first, every
// signal is reported once queued, and the affected driver calls run inside a device_driver_barrier.
// The tracking is process-wide rather than per backend, since AMD's deadlock crosses from D3D12 to Vulkan.
//
// The barrier never makes a signaller wait.
// While one is up, a submission that would wait on an unsignalled value holds itself back until that value's signal
// has been submitted; the barrier waits for the waits already queued to be matched by their signals.
// The transfer actors' own waits only ever name each other's signals and never form a cycle, so they always finish.
// A streaming upload fed by a caller's stream_source is the exception: its signal is queued only once the source
// reports `done`, so a barrier waits for any such stream a submitted list is already waiting on.
// That wait is bounded only by the caller's source, on every vendor — and a barrier on the thread that feeds the
// source never returns.
// Without the barrier those drivers would hang there for good instead, since queueing that signal needs their lock.

namespace sg::impl
{
struct forward_wait_state;
class device_driver_barrier;

/// Before queueing a submission that waits on `value` of the timeline `state` belongs to.
/// Returns once the wait is safe to queue: counted as a pending wait-before-signal, or — while a device_driver_barrier
/// is up — once the signal of `value` has itself been submitted, so no new one appears across the driver call.
/// Without threads it never blocks, since the barrier's own thread is the one that must submit the signal.
void before_forward_wait(forward_wait_state& state, u64 value);

/// After a submission that signals `value` on the timeline `state` belongs to has been queued.
void note_signal_submitted(forward_wait_state& state, u64 value);

/// Returns once the signal of `value` on the timeline `state` belongs to has been queued.
/// For a submission to the very queue that signal goes to: a queue runs its submissions in order, so a wait queued
/// there ahead of its signal blocks the queue, and the signal behind it, for good.
/// Without threads it drives the transfer actors through cc::thread_pump_all until the signal is queued.
void wait_for_signal_submitted(forward_wait_state& state, u64 value);

/// How many device_driver_barriers are up, and how many timelines have a wait queued ahead of its signal, process-wide.
/// For a test to know a driver call has reached a barrier that must wait; nothing else should branch on them.
[[nodiscard]] int device_driver_barriers_up();
[[nodiscard]] int pending_forward_wait_timelines();
} // namespace sg::impl

/// One completion timeline's wait-before-signal bookkeeping, kept beside the timeline.
/// Both fields only ever rise, and only under the process-wide lock behind the functions above.
struct sg::impl::forward_wait_state
{
    u64 max_waited = 0;       // the highest value any queued submission waits on
    u64 signal_submitted = 0; // the highest value whose signal has been queued
};

/// Around a driver call that deadlocks against pending wait-before-signal, under a device_lifecycle_hold.
/// Today that is vulkan's instance creation, and its device creation and destruction.
/// Construction holds new wait-before-signal back and waits until every one already queued is matched by its signal.
/// A wait of more than a few seconds is logged as a warning, since it is usually a stream whose source is stalled.
/// Without threads nothing else can submit those signals, so it drives the transfer actors itself through
/// cc::thread_pump_all until they have.
class sg::impl::device_driver_barrier
{
public:
    device_driver_barrier();
    ~device_driver_barrier();

    device_driver_barrier(device_driver_barrier const&) = delete;
    device_driver_barrier& operator=(device_driver_barrier const&) = delete;
};

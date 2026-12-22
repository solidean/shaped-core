// dx12 epoch system: advance/retire, waits, and deferred-deletion staging.
// The epoch *concept* — counter plus contract — is defined in sg::; this is dx12's concrete realization.
// See libs/graphics/shaped-graphics/docs/concepts/epochs.md.
// Device-level teardown (shutdown) lives in dx12_context.cc.

#include <clean-core/common/profiling.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/exceptions.hh>
#include <shaped-graphics/resource/raw_buffer.hh>
#include <shaped-graphics/resource/raw_texture.hh>

namespace sg::backend::dx12
{
sg::epoch dx12_context::completed_epoch() const
{
    // The epoch fence's completed value *is* the last fully-finished epoch, since the epoch value is signaled at end-of-epoch.
    // Before the first advance it reads 0, so report first-1.
    u64 const first_minus_one = u64(sg::epoch::first) - 1;
    if (!_epoch_fence)
        return sg::epoch(first_minus_one);
    u64 const v = _epoch_fence->GetCompletedValue();
    return sg::epoch(v < u64(sg::epoch::first) ? first_minus_one : v);
}

void dx12_context::do_advance_epoch()
{
    CC_ASSERT(!_is_shut_down, "cannot advance a shut-down context");
    CC_ASSERT(_open_command_lists.load(std::memory_order_relaxed) == 0, "all command lists opened this epoch must be "
                                                                        "submitted or dropped before advancing");

    sg::epoch const last = _current_epoch;
    _current_epoch = sg::epoch(u64(last) + 1);

    // Snapshot the inline upload ring cursor as `last`'s boundary; its space frees once `last` retires.
    _upload_inline.on_epoch_advance(last);
    // Same for the inline download ring, but its span frees once the actor drains `last`'s readback copies, not at GPU retire — so the hook is only needed here.
    _download_inline.on_epoch_advance(last);
    // Same again for the transient descriptor ring: snapshot `last`'s window, freed once `last` retires.
    _descriptor_heap.on_epoch_advance(last);
    _sampler_heap.on_epoch_advance(last); // and the transient sampler ring


    // Auto-expire `last`'s transient buffers: their placed storage in ctx.transient's heap is reused by the new epoch.
    // Marking them expired now releases each resource into the deferred-deletion staging area.
    // Done before the staged drain below, so those releases are attributed to `last`.
    // Outside any lock — expire() re-enters schedule_deferred_deletion, which takes _epoch_state.
    cc::vector<std::weak_ptr<sg::raw_buffer const>> const expiring_transient = _transient_expiring.lock(
        [](cc::vector<std::weak_ptr<sg::raw_buffer const>>& v)
        {
            auto out = cc::move(v);
            v.clear();
            return out;
        });
    for (auto& w : expiring_transient)
        if (auto const b = w.lock())
            b->expire();

    // Same for `last`'s transient textures: dedicated for now, but the transient contract still expires them here, attributing their deferred deletion to `last`.
    cc::vector<std::weak_ptr<sg::raw_texture const>> const expiring_textures = _transient_expiring_textures.lock(
        [](cc::vector<std::weak_ptr<sg::raw_texture const>>& v)
        {
            auto out = cc::move(v);
            v.clear();
            return out;
        });
    for (auto& w : expiring_textures)
        if (auto const t = w.lock())
            t->expire();

    // And `last`'s transient TLASes, whose storage the loop above expired: a handle held past it reports itself expired.
    cc::vector<std::weak_ptr<sg::tlas const>> const expiring_tlases = _transient_expiring_tlases.lock(
        [](cc::vector<std::weak_ptr<sg::tlas const>>& v)
        {
            auto out = cc::move(v);
            v.clear();
            return out;
        });
    for (auto& w : expiring_tlases)
        if (auto const t = w.lock())
            t->expire();
    _placed_pool->release_idle(u64(_current_epoch));

    // Signal end-of-epoch: enqueues "epoch `last` finished" after all of its recorded GPU work.
    HRESULT const hr = _queue->Signal(_epoch_fence.Get(), u64(last));
    if (FAILED(hr))
    {
        if (note_device_removed_if_lost(hr, "epoch Signal"))
            throw sg::device_lost_exception(device_loss_reason());
        CC_ASSERT(false, "ID3D12CommandQueue::Signal failed");
    }

    // Package everything `last` owns and push it onto the in-flight FIFO.
    // Externally synchronized, so no submit races the allocator drain; the lock is for correctness, not contention.
    dx12_epoch_data data;
    data.epoch_id = last;
    data.allocators = _cmd_pool.drain_in_epoch_allocators();
    _epoch_state.lock(
        [&](dx12_epoch_state& s)
        {
            data.expiring = cc::move(s.staged);
            s.staged = {};
            s.in_flight.push_back(cc::move(data));
        });


    // Apply a pending ctx.transient.set_budget() now that the new epoch is open: it drains all in-flight epochs and resizes the transient heap.
    // Rare — only after a set_budget — so the stall is acceptable.
    apply_pending_transient_budget();

    // Same for the inline upload/download ring budgets (ctx.upload.set_inline_budget / ctx.download.set_budget).
    // Each drains in-flight epochs — the download ring also waits out its actor — then reallocates.
    // A no-op unless a budget change is pending.
    _upload_inline.apply_pending_budget();
    _download_inline.apply_pending_budget();
}

int dx12_context::in_flight_epoch_count()
{
    return _epoch_state.lock([](dx12_epoch_state& s) { return int(s.in_flight.size()); });
}

void dx12_context::block_until_submissions_complete()
{
    CC_RECORD_SCOPE("sg.epoch.block_until_submissions_complete");

    // A submitted list may be waiting on the async-upload completion fence, which only the copy actor signals.
    // Where that actor has no thread of its own, the GPU would never reach the value below and this would never return.
    drain_transfers();

    if (!_submission_fence)
        return;

    // The last token handed out, so this covers everything submitted so far and nothing that has not been.
    u64 const issued = _next_submission.lock([](sg::submission_token& next) { return u64(next); });
    if (issued <= u64(sg::submission_token::first))
        return; // nothing has ever been submitted
    u64 const target = issued - 1;

    if (_submission_fence->GetCompletedValue() < target)
    {
        // A per-call event rather than a shared one, for the same reason wait_for_epoch uses one: this is safe to call
        // from any thread, and a single reused event cannot serve concurrent waiters.
        HANDLE const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        CC_ASSERT(event != nullptr, "CreateEventW failed for the submission fence wait");
        HRESULT const hr = _submission_fence->SetEventOnCompletion(target, event);
        CC_ASSERT(SUCCEEDED(hr), "ID3D12Fence::SetEventOnCompletion failed");
        {
            auto const waited = sg::impl::gpu_wait_scope(_stats);
            WaitForSingleObject(event, INFINITE);
        }
        CloseHandle(event);

        // A removed device completes every pending wait immediately, since the fence jumps to UINT64_MAX.
        if (note_device_removed_if_lost(S_OK, "submission fence wait"))
            throw sg::device_lost_exception(device_loss_reason());
    }
}

void dx12_context::block_until_transfers_drained()
{
    CC_RECORD_SCOPE("sg.epoch.block_until_transfers_drained");

    // Everything an actor could still be holding, in the order the work flows: the pump releases whatever runs on the
    // calling thread, and the ring's own accounting is what an actor with a thread of its own is observed through.
    while (cc::thread_pump_all())
    {
    }
    _download_inline.wait_until_submitted_drained();
    _download_async.wait_until_idle();

    // Uploads too, which is what makes the doc comment on block_until_transfers_drained true: "every transfer actor"
    // meant the two download ones until now.
    // An upload is drained when its copy has RUN, not when it was staged — the drain records carry that.
    _upload_async.wait_until_idle();
}

void dx12_context::retire_completed_epochs()
{
    if (!_epoch_fence)
        return;
    u64 const completed = _epoch_fence->GetCompletedValue();
    // The second release gate — how far the copy queue has drained past the resource's own pending value — is now
    // asked per resource, since each carries its own timeline (see dx12_group_value::has_reached below).

    // Reclaim inline upload ring space held by every epoch the GPU has now finished.
    _upload_inline.on_epochs_completed(sg::epoch(completed));
    // Reclaim transient descriptor ring slots the same way — the epoch fence proves the slots are idle.
    _descriptor_heap.on_epochs_completed(sg::epoch(completed));
    _sampler_heap.on_epochs_completed(sg::epoch(completed));

    // Under the lock: drain finished epochs, then partition every expiring resource by whether the copy queue has also passed its `copy_wait`.
    // That covers resources from those epochs and from the copy-deferred hold-back.
    // Ready ones are released outside the lock; the rest stay on `copy_deferred` for the next sweep.
    cc::vector<dx12_epoch_data> done;
    cc::vector<dx12_expiring_resource> ready;
    _epoch_state.lock(
        [&](dx12_epoch_state& s)
        {
            while (!s.in_flight.empty() && u64(s.in_flight.front().epoch_id) <= completed)
                done.push_back(s.in_flight.pop_front());

            auto const gate = [&](dx12_expiring_resource& r, cc::vector<dx12_expiring_resource>& not_ready)
            {
                if (r.copy_wait.has_reached())
                    ready.push_back(cc::move(r));
                else
                    not_ready.push_back(cc::move(r));
            };

            // Re-check the existing hold-back: release what the copy queue has finished, keep the rest.
            cc::vector<dx12_expiring_resource> still_pending;
            for (auto& r : s.copy_deferred)
                gate(r, still_pending);
            s.copy_deferred = cc::move(still_pending);

            // Retired epochs' resources: release now, or hold back if the copy queue is still behind.
            for (auto& e : done)
                for (auto& r : e.expiring)
                    gate(r, s.copy_deferred);
        });

    // Allocators are safe to reset now, since every command list sourced from them has finished — so hand them back to the pool, which resets each and returns it to its queue's free list.
    for (auto& e : done)
        _cmd_pool.reclaim_allocators(cc::move(e.allocators));

    cc::vector<cc::unique_function<void()>> finalizers;
    for (auto& r : ready)
        release_expiring(r, finalizers);

    // Run finalizers outside the lock — they may be slow or re-entrant, and the thread is not fixed.
    for (auto& f : finalizers)
        f();
}

void dx12_context::wait_for_epoch(sg::epoch e)
{
    // A STALL: the CPU is waiting on the GPU, and how long says whether the frame is GPU-bound.
    CC_RECORD_SCOPE("sg.epoch.wait");

    // Ordering matters: drain the copy actors before blocking.
    // A list submitted this epoch may be waiting on the async-upload completion fence, which only the copy actor signals.
    // Where the actor has no thread of its own, the GPU would never reach the epoch signal and the wait below would never return.
    // With threads this is a single false test.
    // Covers drain_at_shutdown too, which routes through here.
    drain_transfers();

    if (_epoch_fence)
    {
        u64 const target = u64(e);
        if (_epoch_fence->GetCompletedValue() < target)
        {
            // A per-call event, not a shared one: the wait/retire family is safe to call from any thread, e.g. ring back-pressure during concurrent recording.
            // A single reused event cannot serve concurrent waiters, and a fence accepts many concurrent SetEventOnCompletion registrations.
            HANDLE const event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            CC_ASSERT(event != nullptr, "CreateEventW failed for the epoch fence wait");
            HRESULT const hr = _epoch_fence->SetEventOnCompletion(target, event);
            CC_ASSERT(SUCCEEDED(hr), "ID3D12Fence::SetEventOnCompletion failed");
            {
                auto const waited = sg::impl::gpu_wait_scope(_stats);
                WaitForSingleObject(event, INFINITE);
            }
            CloseHandle(event);

            // A removed device completes every pending fence wait immediately, since the fence jumps to UINT64_MAX.
            // Detect that here so a blocked frame surfaces device loss instead of racing on past a bogus fence value.
            if (note_device_removed_if_lost(S_OK, "epoch fence wait"))
                throw sg::device_lost_exception(device_loss_reason());
        }
    }
    process_completed_epochs();
}

void dx12_context::wait_for_next_inflight_epoch()
{
    // The other stall: too many frames in flight, so the CPU waits for one to retire.
    CC_RECORD_SCOPE("sg.epoch.wait_inflight");

    cc::optional<sg::epoch> oldest = _epoch_state.lock(
        [](dx12_epoch_state& s) -> cc::optional<sg::epoch>
        {
            if (s.in_flight.empty())
                return {};
            return s.in_flight.front().epoch_id;
        });
    if (oldest.has_value())
        wait_for_epoch(oldest.value());
}

bool dx12_context::are_transfers_drained() const
{
    return _download_inline.is_submitted_drained() && _download_async.is_idle() && _upload_async.is_idle();
}

sg::submission_token dx12_context::last_issued_submission()
{
    if (!_submission_fence)
        return sg::submission_token::not_submitted;
    u64 const issued = _next_submission.lock([](sg::submission_token& next) { return u64(next); });
    return issued <= u64(sg::submission_token::first) ? sg::submission_token::not_submitted
                                                      : sg::submission_token(issued - 1);
}

void dx12_context::arm_completion_signal(u64 submission, u64 epoch)
{
    if (_completion_waiter == nullptr)
        _completion_waiter = std::make_unique<sg::impl::completion_waiter>(sg::impl::completion_waiter::hooks{
            .park = [this](u64 s, u64 e, u64 generation) { park_for_completion_signal(s, e, generation); },
            .wake = [this](u64 generation) { wake_completion_signal(generation); },
            .settle = [this] { settle_due_completions(); },
            .open_epoch = [this] { return u64(current_epoch()); },
            .is_device_lost = [this] { return is_device_lost(); },
        });
    _completion_waiter->arm(submission, epoch);
}

void dx12_context::park_for_completion_signal(u64 submission, u64 epoch, u64 wake_generation)
{
    (void)wake_generation; // an auto-reset event holds a wake until it is consumed, so none can be missed
    if (_completion_wake_event == nullptr)
        return;

    HANDLE events[3] = {};
    DWORD count = 0;
    DWORD submission_index = MAXDWORD;
    DWORD epoch_index = MAXDWORD;
    if (submission != 0 && _submission_fence)
    {
        if (_armed_submission != submission)
        {
            HRESULT const hr = _submission_fence->SetEventOnCompletion(submission, _completion_submission_event);
            CC_ASSERT(SUCCEEDED(hr), "ID3D12Fence::SetEventOnCompletion failed for the completion signal");
            _armed_submission = submission;
        }
        submission_index = count;
        events[count++] = _completion_submission_event;
    }
    if (epoch != 0 && _epoch_fence)
    {
        if (_armed_epoch != epoch)
        {
            HRESULT const hr = _epoch_fence->SetEventOnCompletion(epoch, _completion_epoch_event);
            CC_ASSERT(SUCCEEDED(hr), "ID3D12Fence::SetEventOnCompletion failed for the completion signal");
            _armed_epoch = epoch;
        }
        epoch_index = count;
        events[count++] = _completion_epoch_event;
    }
    events[count++] = _completion_wake_event;

    DWORD const r = WaitForMultipleObjects(count, events, FALSE, INFINITE);
    // A fired registration is spent, so the next wait for that target has to register again.
    if (r == WAIT_OBJECT_0 + submission_index)
        _armed_submission = 0;
    else if (r == WAIT_OBJECT_0 + epoch_index)
        _armed_epoch = 0;

    // A removed device completes every registration at once, since its fences jump to UINT64_MAX.
    note_device_removed_if_lost(S_OK, "completion signal wait");
}

void dx12_context::wake_completion_signal(u64 generation)
{
    (void)generation;
    if (_completion_wake_event != nullptr)
        SetEvent(_completion_wake_event);
}

bool dx12_context::is_submission_complete(sg::submission_token token) const
{
    if (token == sg::submission_token::not_submitted)
        return false;
    if (!_submission_fence)
        return true;
    return _submission_fence->GetCompletedValue() >= u64(token);
}

void dx12_context::do_defer_until_retired(cc::unique_function<void()> fn)
{
    // An expiring resource that owns no handle, carrying only the finalizer.
    auto expiring = dx12_expiring_resource{};
    expiring.finalizers.push_back(cc::move(fn));
    schedule_deferred_deletion(cc::move(expiring));
}

void dx12_context::schedule_deferred_deletion(dx12_expiring_resource expiring)
{
    // Attributed to whatever epoch is open now; moved into that epoch's payload at the next advance.
    _epoch_state.lock([&](dx12_epoch_state& s) { s.staged.push_back(cc::move(expiring)); });
}
} // namespace sg::backend::dx12

// vulkan epoch system: advance/retire, waits, and deferred-deletion staging.
// The per-epoch bookkeeping types live in vulkan_epoch.hh, device-level teardown in vulkan_context.cc.

#include <clean-core/common/profiling.hh>
#include <clean-core/thread/thread_pump.hh>
#include <shaped-graphics/backends/vulkan/vulkan_context.hh>
#include <shaped-graphics/exceptions.hh>

namespace sg::backend::vulkan
{
sg::epoch vulkan_context::completed_epoch() const
{
    // The epoch timeline's counter *is* the last fully-finished epoch, since the epoch value is signaled at end-of-epoch.
    // It starts at first-1, so before the first advance it reports first-1.
    u64 const first_minus_one = u64(sg::epoch::first) - 1;
    if (_epoch_timeline == VK_NULL_HANDLE)
        return sg::epoch(first_minus_one);
    u64 value = 0;
    vkGetSemaphoreCounterValue(_device, _epoch_timeline, &value);
    return sg::epoch(value < u64(sg::epoch::first) ? first_minus_one : value);
}

void vulkan_context::do_advance_epoch()
{
    CC_ASSERT(!_is_shut_down, "cannot advance a shut-down context");
    CC_ASSERT(_open_command_lists.load(std::memory_order_relaxed) == 0, "all command lists opened this epoch must be "
                                                                        "submitted or dropped before advancing");

    sg::epoch const last = _current_epoch;
    _current_epoch = sg::epoch(u64(last) + 1);

    // Signal end-of-epoch on the direct queue: an empty submit that raises the epoch timeline to `last`
    // once all of epoch `last`'s recorded GPU work has finished (the core invariant).
    u64 const signal_value = u64(last);
    auto const timeline_info = VkTimelineSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &signal_value,
    };
    auto const submit = VkSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = &timeline_info,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &_epoch_timeline,
    };
    VkResult const r = _queue_guard.lock([&](int&) { return vkQueueSubmit(_queue, 1, &submit, VK_NULL_HANDLE); });
    if (r != VK_SUCCESS)
    {
        if (note_device_lost_if_lost(r, "epoch signal vkQueueSubmit"))
            throw sg::device_lost_exception(device_loss_reason());
        CC_ASSERT(false, "vkQueueSubmit (epoch signal) failed");
    }

    // The ring's bytes were read by GPU copies recorded in `last`, so its span is only reclaimable once `last` retires.
    // Record where it ended before the epoch is packaged.
    _upload_inline.on_epoch_advance(last);
    _download_inline.on_epoch_advance(last);
    _descriptor_heap.on_epoch_advance(last);

    // Auto-expire `last`'s transient resources: the transient heap reuses their storage for the new epoch, so a
    // handle held past it must report itself expired rather than name recycled bytes.
    // Done before the staged drain below, so each release is attributed to `last`.
    // Outside any lock — expire() re-enters schedule_deferred_deletion, which takes _epoch_state.
    auto const expiring_buffers = _transient_expiring.lock(
        [](cc::vector<std::weak_ptr<sg::raw_buffer const>>& v)
        {
            auto out = cc::move(v);
            v.clear();
            return out;
        });
    for (auto const& w : expiring_buffers)
        if (auto const b = w.lock())
            b->expire();

    auto const expiring_textures = _transient_expiring_textures.lock(
        [](cc::vector<std::weak_ptr<sg::raw_texture const>>& v)
        {
            auto out = cc::move(v);
            v.clear();
            return out;
        });
    for (auto const& t : expiring_textures)
        if (auto const tex = t.lock())
            tex->expire();

    // And `last`'s transient TLASes, whose storage the loop above expired: a handle held past it reports itself expired.
    auto const expiring_tlases = _transient_expiring_tlases.lock(
        [](cc::vector<std::weak_ptr<sg::tlas const>>& v)
        {
            auto out = cc::move(v);
            v.clear();
            return out;
        });
    for (auto const& t : expiring_tlases)
        if (auto const tlas = t.lock())
            tlas->expire();

    // Package everything `last` owns and push it onto the in-flight FIFO.
    // Advance is externally synchronized, so the pool drain races no submit — but the deletion staging below is fed from any thread.
    vulkan_epoch_data data;
    data.epoch_id = last;
    data.command_pools = _command_pools.lock(
        [](vulkan_command_pool_set& p)
        {
            cc::vector<vulkan_command_pool> out = cc::move(p.in_epoch);
            p.in_epoch = {};
            return out;
        });
    _epoch_state.lock(
        [&](vulkan_epoch_state& s)
        {
            data.expiring = cc::move(s.staged);
            s.staged = {};
            s.in_flight.push_back(cc::move(data));
        });

    // Apply a pending ctx.transient.set_budget() now that the new epoch is open: it drains all in-flight epochs and resizes the transient heap.
    // Rare — only after a set_budget — so the stall is acceptable.
    apply_pending_transient_budget();

    // Same for the inline upload/download ring budgets (ctx.upload.set_inline_budget / ctx.download.set_budget).
    // Each drains in-flight epochs — the download ring also waits its actor out — then reallocates.
    // A no-op unless a budget change is pending.
    _upload_inline.apply_pending_budget();
    _download_inline.apply_pending_budget();
}

bool vulkan_context::has_epochs_in_flight()
{
    return _epoch_state.lock([](vulkan_epoch_state& s) { return !s.in_flight.empty(); });
}

int vulkan_context::in_flight_epoch_count()
{
    return _epoch_state.lock([](vulkan_epoch_state& s) { return int(s.in_flight.size()); });
}

void vulkan_context::block_until_submissions_complete()
{
    CC_RECORD_SCOPE("sg.epoch.block_until_submissions_complete");

    if (_submission_timeline == VK_NULL_HANDLE)
        return;

    // The last token handed out, so this covers everything submitted so far and nothing that has not been.
    u64 const issued = _next_submission.lock([](sg::submission_token& next) { return u64(next); });
    if (issued <= u64(sg::submission_token::first))
        return; // nothing has ever been submitted
    u64 const target = issued - 1;

    u64 current = 0;
    vkGetSemaphoreCounterValue(_device, _submission_timeline, &current);

    // Yield before blocking, for the same reason wait_for_epoch does: submitted work may be waiting on an async
    // transfer's completion value, and without a thread of its own the copy actor runs on whoever sweeps the pump.
    while (current < target && cc::thread_pump_all())
        vkGetSemaphoreCounterValue(_device, _submission_timeline, &current);

    if (current < target)
    {
        auto const wait = VkSemaphoreWaitInfo{
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
            .semaphoreCount = 1,
            .pSemaphores = &_submission_timeline,
            .pValues = &target,
        };
        auto const wr = [&]
        {
            auto const waited = sg::impl::gpu_wait_scope(_stats);
            return vkWaitSemaphores(_device, &wait, UINT64_MAX);
        }();
        if (note_device_lost_if_lost(wr, "submission semaphore wait"))
            throw sg::device_lost_exception(device_loss_reason());
    }
}

void vulkan_context::block_until_transfers_drained()
{
    CC_RECORD_SCOPE("sg.epoch.block_until_transfers_drained");

    // Everything an actor could still be holding, in the order the work flows: the pump releases whatever runs on the
    // calling thread, and the ring's own accounting is what an actor with a thread of its own is observed through.
    while (cc::thread_pump_all())
    {
    }
    _download_inline.wait_until_idle();
    _download_async.wait_until_idle();

    // Uploads too — see the dx12 twin.
    // An upload is drained when its copy has run, not when it was staged.
    _upload_async.wait_until_idle();
}

void vulkan_context::retire_completed_epochs()
{
    if (_epoch_timeline == VK_NULL_HANDLE)
        return;
    u64 completed = 0;
    vkGetSemaphoreCounterValue(_device, _epoch_timeline, &completed);

    // Drain finished epochs (oldest first, FIFO is sorted) under the lock; reclaim outside it.
    cc::vector<vulkan_epoch_data> done = _epoch_state.lock(
        [&](vulkan_epoch_state& s)
        {
            cc::vector<vulkan_epoch_data> out;
            while (!s.in_flight.empty() && u64(s.in_flight.front().epoch_id) <= completed)
                out.push_back(s.in_flight.pop_front());
            return out;
        });

    // Pools are safe to reset now — every command buffer sourced from them has finished — so reset them
    // and return them to the free pool.
    _command_pools.lock(
        [&](vulkan_command_pool_set& p)
        {
            for (auto& e : done)
                for (auto& cp : e.command_pools)
                {
                    vkResetCommandPool(_device, cp.pool, 0);
                    p.free.push_back(cp);
                }
        });

    // Every epoch up to `completed` has finished on the GPU, so the staging bytes their copies read are free.
    _upload_inline.on_epochs_completed(sg::epoch(completed));
    _download_inline.on_epochs_completed(sg::epoch(completed));
    _descriptor_heap.on_epochs_completed(sg::epoch(completed));

    // A resource still named by an unfinished transfer-queue copy is put back rather than released, and retried on
    // a later cycle — the epoch says the graphics queue is done with it, not the transfer queue.
    cc::vector<vulkan_expiring_resource> deferred;
    cc::vector<cc::unique_function<void()>> finalizers;
    for (auto& e : done)
        for (auto& res : e.expiring)
        {
            if (res.copy_wait.is_pending() && !res.copy_wait.has_reached())
            {
                deferred.push_back(cc::move(res));
                continue;
            }
            release_expiring(_device, res, finalizers);
        }

    if (!deferred.empty())
        _epoch_state.lock(
            [&](vulkan_epoch_state& s)
            {
                for (auto& res : deferred)
                    s.staged.push_back(cc::move(res));
            });

    // Run finalizers outside the lock — they may be slow or re-entrant, and the thread is not fixed.
    for (auto& f : finalizers)
        f();
}

void vulkan_context::wait_for_epoch(sg::epoch e)
{
    if (_epoch_timeline != VK_NULL_HANDLE)
    {
        u64 const target = u64(e);
        u64 current = 0;
        vkGetSemaphoreCounterValue(_device, _epoch_timeline, &current);

        // Yield before blocking.
        //
        // The GPU work this epoch is waiting on may itself be waiting on an async transfer's completion value, and
        // where the copy actor has no thread of its own it runs on whoever sweeps the pump registry.
        // Blocking straight into vkWaitSemaphores would therefore be a deadlock rather than a slow path: the only
        // thread that could signal the value is the one parked in the wait.
        while (current < target && cc::thread_pump_all())
            vkGetSemaphoreCounterValue(_device, _epoch_timeline, &current);

        if (current < target)
        {
            auto const wait = VkSemaphoreWaitInfo{
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                .semaphoreCount = 1,
                .pSemaphores = &_epoch_timeline,
                .pValues = &target,
            };
            auto const wr = [&]
            {
                auto const waited = sg::impl::gpu_wait_scope(_stats);
                return vkWaitSemaphores(_device, &wait, UINT64_MAX);
            }();
            if (note_device_lost_if_lost(wr, "epoch semaphore wait"))
                throw sg::device_lost_exception(device_loss_reason());
        }
    }
    process_completed_epochs();
}

void vulkan_context::wait_for_submission_token(sg::submission_token token)
{
    if (_submission_timeline == VK_NULL_HANDLE || token == sg::submission_token::not_submitted)
        return;

    u64 const target = u64(token);
    u64 current = 0;
    vkGetSemaphoreCounterValue(_device, _submission_timeline, &current);
    if (current >= target)
        return;

    auto const wait = VkSemaphoreWaitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores = &_submission_timeline,
        .pValues = &target,
    };
    auto const r = [&]
    {
        auto const waited = sg::impl::gpu_wait_scope(_stats);
        return vkWaitSemaphores(_device, &wait, UINT64_MAX);
    }();
    note_device_lost_if_lost(r, "submission semaphore wait");
}

void vulkan_context::wait_for_next_inflight_epoch()
{
    cc::optional<sg::epoch> oldest = _epoch_state.lock(
        [](vulkan_epoch_state& s) -> cc::optional<sg::epoch>
        {
            if (s.in_flight.empty())
                return {};
            return s.in_flight.front().epoch_id;
        });
    if (oldest.has_value())
        wait_for_epoch(oldest.value());
}

bool vulkan_context::are_transfers_drained() const
{
    return _download_inline.is_idle() && _download_async.is_idle() && _upload_async.is_idle();
}

sg::submission_token vulkan_context::last_issued_submission()
{
    if (_submission_timeline == VK_NULL_HANDLE)
        return sg::submission_token::not_submitted;
    u64 const issued = _next_submission.lock([](sg::submission_token& next) { return u64(next); });
    return issued <= u64(sg::submission_token::first) ? sg::submission_token::not_submitted
                                                      : sg::submission_token(issued - 1);
}

void vulkan_context::arm_completion_signal(u64 submission, u64 epoch)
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

void vulkan_context::park_for_completion_signal(u64 submission, u64 epoch, u64 wake_generation)
{
    if (_completion_wake_timeline == VK_NULL_HANDLE)
        return;

    VkSemaphore semaphores[3] = {};
    u64 values[3] = {};
    u32 count = 0;
    if (submission != 0 && _submission_timeline != VK_NULL_HANDLE)
    {
        semaphores[count] = _submission_timeline;
        values[count++] = submission;
    }
    if (epoch != 0 && _epoch_timeline != VK_NULL_HANDLE)
    {
        semaphores[count] = _epoch_timeline;
        values[count++] = epoch;
    }
    semaphores[count] = _completion_wake_timeline;
    values[count++] = wake_generation + 1;

    auto const wait = VkSemaphoreWaitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .flags = VK_SEMAPHORE_WAIT_ANY_BIT,
        .semaphoreCount = count,
        .pSemaphores = semaphores,
        .pValues = values,
    };
    VkResult const r = vkWaitSemaphores(_device, &wait, UINT64_MAX);
    note_device_lost_if_lost(r, "completion signal wait");
}

void vulkan_context::wake_completion_signal(u64 generation)
{
    if (_completion_wake_timeline == VK_NULL_HANDLE)
        return;
    // An empty submit raises it rather than vkSignalSemaphore: synchronization validation re-checks every pending
    // command buffer on a host signal and reports hazards between copies one queue already runs in order.
    auto const timeline_info = VkTimelineSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        .signalSemaphoreValueCount = 1,
        .pSignalSemaphoreValues = &generation,
    };
    auto const submit = VkSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .pNext = &timeline_info,
        .signalSemaphoreCount = 1,
        .pSignalSemaphores = &_completion_wake_timeline,
    };
    VkResult const r = _queue_guard.lock([&](int&) { return vkQueueSubmit(_queue, 1, &submit, VK_NULL_HANDLE); });
    note_device_lost_if_lost(r, "completion signal wake");
}

bool vulkan_context::is_submission_complete(sg::submission_token token) const
{
    if (token == sg::submission_token::not_submitted)
        return false;
    if (_submission_timeline == VK_NULL_HANDLE)
        return true;
    u64 value = 0;
    vkGetSemaphoreCounterValue(_device, _submission_timeline, &value);
    return value >= u64(token);
}

void vulkan_context::do_defer_until_retired(cc::unique_function<void()> fn)
{
    // An expiring resource that owns no handle, carrying only the finalizer.
    auto expiring = vulkan_expiring_resource{};
    expiring.finalizers.push_back(cc::move(fn));
    schedule_deferred_deletion(cc::move(expiring));
}

void vulkan_context::schedule_deferred_deletion(vulkan_expiring_resource expiring)
{
    // Attributed to whatever epoch is open now; moved into that epoch's payload at the next advance.
    _epoch_state.lock([&](vulkan_epoch_state& s) { s.staged.push_back(cc::move(expiring)); });
}
} // namespace sg::backend::vulkan

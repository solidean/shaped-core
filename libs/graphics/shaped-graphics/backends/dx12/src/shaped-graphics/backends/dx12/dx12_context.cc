// dx12_context: device-level lifetime bodies (shutdown / teardown). The heavier bring-up path
// lives in dx12_context.create.cc.

#include <clean-core/record/domain.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/exceptions.hh>

namespace sg::backend::dx12
{
CC_REC_DEFINE_DOMAIN(g_rec_domain, "sg.dx12");

void dx12_context::shutdown()
{
    if (_is_shut_down)
        return;

    // before the lock: the warm-up holds it shared while it records
    _builder_warmup.join();
    sg::impl::device_lifecycle_hold const lifecycle; // see impl/device_lifecycle.hh

    // Release per-context routine instances first: they may cache epoch/allocator-managed resources
    // (e.g. an init_once buffer) that must be freed before the resource systems below are torn down.
    routines.clear();

    // Close the final epoch and drain: this frees every resource (in-flight and staged) and runs finalizers
    // before the device is released.
    // Externally synchronized: no create/submit/drop may run concurrently with shutdown.
    if (_queue && _epoch_fence)
    {
        // A lost device cannot close its epoch, Signal and the waits failing with the loss, which must not throw out of a destructor.
        // Its fences all read as complete, so retiring the completed epochs releases what the drain would have.
        auto closed = false;
        if (!is_device_lost())
        {
            try
            {
                advance_epoch();
                drain_at_shutdown();
                closed = true;
            }
            catch (sg::device_lost_exception const&)
            {
            }
        }
        if (!closed)
            retire_completed_epochs();
        // the final epoch's records are decoded while the download path still runs
        release_debug_windows();
    }
    _software_pool.shutdown();

    // Drain + join the download actor and release the ring buffers while the submission fence is still
    // alive (the actor may block on it). The GPU is idle by now, so pending copies complete promptly.
    _download_inline.shutdown();
    _upload_inline.shutdown();
    // The async upload + download actors run on independent copy queues, which advance-and-wait did not drain, so their shutdown waits for those queues to idle.
    // Do it while the copy queues and fences are alive.
    _upload_async.shutdown();
    _download_async.shutdown();

    // Both the direct and copy queues are idle now.
    // The async actor's own shutdown may have dropped the last reference to a buffer — its in-flight upload — after the final advance already ran, staging a fresh deferred deletion.
    // Copy-deferred hold-backs may also still be waiting on the now fully signaled copy fence.
    // Nothing else will sweep these, so release them here while the device is alive.
    {
        cc::vector<dx12_expiring_resource> leftover = _epoch_state.lock(
            [](dx12_epoch_state& s)
            {
                cc::vector<dx12_expiring_resource> out = cc::move(s.staged);
                for (auto& r : s.copy_deferred)
                    out.push_back(cc::move(r));
                s.staged = {};
                s.copy_deferred = {};
                return out;
            });
        cc::vector<cc::unique_function<void()>> finalizers;
        for (auto& r : leftover)
            release_expiring(r, finalizers);
        for (auto& f : finalizers)
            f();
    }

    // after the sweep above, whose finalizers give the last of them back
    _placed_pool->clear();

    _cmd_pool.shutdown();
    _query_system.shutdown();

    // After the leftover sweep above, so any group a still-expiring resource held has already been released.
    // Groups outliving this simply destroy their fences instead of returning to a list that is gone.
    _group_pool.shutdown();

    // The waiter may be parked on both fences, so it is joined before they go.
    if (_completion_waiter != nullptr)
        _completion_waiter->stop();
    stop_completion_signals();
    _submission_fence.Reset();
    _epoch_fence.Reset();
    for (HANDLE* const event : {&_completion_submission_event, &_completion_epoch_event, &_completion_wake_event})
        if (*event != nullptr)
        {
            CloseHandle(*event);
            *event = nullptr;
        }

    // Last thing before the device goes: after this no debug-layer message can reach a context that is on its way out.
    unregister_message_callback();

    // Release the device-level COM objects.
    _queue.Reset();
    _device.Reset();
    _factory.Reset();
    _is_shut_down = true;
}
} // namespace sg::backend::dx12

cc::result<sg::gpu_memory_usage> sg::backend::dx12::dx12_context::query_gpu_memory() const
{
    if (_adapter == nullptr)
        return cc::error("IDXGIAdapter3 unavailable, so this runtime cannot report a video memory budget");

    DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
    if (auto const hr = _adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info); FAILED(hr))
        return cc::error("QueryVideoMemoryInfo failed");

    // The LOCAL segment is memory on the card; NON_LOCAL is system memory the GPU may reach across the bus, and adding
    // them would report a budget far larger than anything the device can actually keep resident.
    return sg::gpu_memory_usage{.budget_bytes = i64(info.Budget), .current_usage_bytes = i64(info.CurrentUsage)};
}

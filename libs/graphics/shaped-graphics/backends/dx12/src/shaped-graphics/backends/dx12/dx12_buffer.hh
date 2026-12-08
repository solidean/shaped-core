#pragma once

#include <clean-core/container/small_vector.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/dx12/dx12_common.hh>
#include <shaped-graphics/backends/dx12/dx12_track_result.hh>
#include <shaped-graphics/backends/dx12/fwd.hh>
#include <shaped-graphics/barrier/command_list_slot.hh>
#include <shaped-graphics/barrier/resource_access_state.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/raw_buffer.hh>

#include <atomic>

namespace sg::backend::dx12
{
/// The D3D12_RESOURCE_DESC for a buffer of this shape.
/// Shared by committed + placed creation and by a memory_heap's requirement query, which must all agree on the exact desc.
/// `size_in_bytes` must be > 0.
/// `is_marked` gives acceleration-structure storage the Agility runtime's flag even where no micromap asked for it.
[[nodiscard]] D3D12_RESOURCE_DESC buffer_resource_desc(isize size_in_bytes,
                                                       sg::buffer_usages usage,
                                                       bool is_marked = false);

} // namespace sg::backend::dx12

/// DirectX 12 implementation of sg::raw_buffer.
/// Holds the ID3D12Resource (GPU-resident, default heap); null for an empty (size 0) buffer.
/// A placed buffer also holds a handle to its backing memory_heap, so the heap outlives the placement.
class sg::backend::dx12::dx12_buffer final : public sg::raw_buffer
{
public:
    dx12_buffer(dx12_context& ctx,
                sg::epoch created_in,
                isize size_in_bytes,
                sg::buffer_usages usage,
                ComPtr<ID3D12Resource> resource,
                sg::memory_heap_handle heap = nullptr)
      : sg::raw_buffer(size_in_bytes, usage),
        _ctx(ctx),
        _live(ctx_base_of(ctx)),
        _creation_epoch(created_in),
        _resource(cc::move(resource)),
        _heap(cc::move(heap))
    {
        acquire_completion_groups();
    }

    // Deferred deletion: hands the GPU handle + finalizers to the context, freed once the owning epoch retires.
    // Freeing here would race the GPU still reading it.
    ~dx12_buffer() override;

    /// Takes this buffer's completion timelines from the context's pool, per its usage flags.
    /// Out of line because dx12_context is incomplete in this header.
    void acquire_completion_groups();

    /// The buffer's GPU virtual address; 0 for an empty, size-0 buffer, whose _resource is null.
    /// Used by the raytracing build path, which references vertices / scratch / result by address.
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS gpu_virtual_address() const
    {
        return _resource ? _resource->GetGPUVirtualAddress() : D3D12_GPU_VIRTUAL_ADDRESS(0);
    }


    // The completion timelines this resource's transfers run on — one per direction, fixed for its lifetime.
    // Acquired at construction (out of line, since the context is incomplete here) and only where the usage flags
    // say a transfer is even possible, so a resource that can never be copied costs no fence.
    // Immutable after construction, which is what lets the record path read them with no lock.
    dx12_completion_group_handle _upload_group;
    dx12_completion_group_handle _download_group;

    dx12_context& _ctx;                       // creating context — outlives this buffer
    sg::context::live_resource _live;         // counts this resource alive against _ctx, construction to destruction
    sg::epoch _creation_epoch;                // epoch this buffer was created in (identity / diagnostics)
    mutable ComPtr<ID3D12Resource> _resource; // mutable: expiry releases it via a const hook
    sg::memory_heap_handle _heap;             // backing heap for a placed buffer; null when dedicated

    // Two per-resource cross-queue sync stamps that make the CPU timeline (submit → async upload → submit) mirror GPU ordering between the direct queue and the async-upload copy queue.
    // Both only ever grow and are never reset — a stale value just yields a cheap already-satisfied wait.
    // Both are mutable + atomic, so they can be stamped through the const buffer handle from any thread.
    // Distinct from the access-state tracking below: that orders direct-queue lists against each other, while these order a copy queue against the direct queue.

    // Forward: highest completion value an ASYNC upload (ctx.upload, not the inline cmd.upload) here will signal on its copy queue.
    // A later direct-queue list that touches this buffer waits for it at submit, so it sees the async write.
    mutable std::atomic<u64> _pending_async_upload_value = 0;

    // Reverse: highest direct-queue submission token of a command list that used this buffer.
    // An async upload here defers its copy until this token completes, so it never overwrites the buffer while an earlier-submitted list still uses it.
    // The async download (ctx.download) reuses it too: its readback defers behind this token, so it reads only after the last direct-queue writer has finished.
    mutable std::atomic<u64> _last_used_submission_token = 0;

    // Forward for the async DOWNLOAD (ctx.download): highest completion value a pending async readback here will signal on the download completion fence.
    // That is dx12_download_async_system::_completion_fence, signaled once the copy-queue read has finished.
    // A later direct-queue list that WRITES this buffer waits for it at submit, so it never overwrites bytes the readback is still reading.
    // `0` means no pending async download.
    mutable std::atomic<u64> _pending_async_download_value = 0;

    // Lifetime-only twin of _pending_async_upload_value, for STREAMING transfers.
    // Deliberately separate: the async stamp does double duty as the forward reader wait, and streaming must not
    // buy the deferred-deletion gate at the price of making every later reader wait on it.
    // Deferred deletion gates on the max of the two; command-list access tracking reads only the async one.
    // promote_to_async() is what moves a streaming transfer's value onto the async stamp as well.
    mutable std::atomic<u64> _pending_stream_copy_value = 0;

    // The same, for a stream that claims a region alone: only deferred deletion reads it.
    // The caller keeps lists off the region, so the rest of the buffer may be used meanwhile without a wait.
    mutable std::atomic<u64> _pending_region_stream_copy_value = 0;

    // The same, on the download timeline, for a STREAMING readback.
    // Command-list access tracking reads it so a list touching a buffer a stream is still reading waits for it,
    // and warns once per stream that it did.
    mutable std::atomic<u64> _pending_stream_download_value = 0;

    // --- concurrent access-state tracking ------------------------------------------------------------
    // Each open command list keys its private intra-list access state by its command_list_slot.
    // Guarded by a mutex because concurrent command lists may record against the same buffer.
    // Unlike a texture there is no canonical between-lists state and no promote/revert: a dx12 buffer's layout is always `general`, since D3D12 decays buffers to COMMON at ExecuteCommandLists.
    // Cross-list ordering rides on that decay, so only *intra-list* hazards ever produce a barrier — each list seeds a fresh state and clears its slot at submit/drop.
    struct access_slot
    {
        sg::resource_access_state state;
        bool active = false;          // this slot's command list has touched the buffer since it started tracking
        bool recorded = false;        // this slot's command list has added the buffer to its finalize set (dedup)
        bool pending_barrier = false; // declared for the current op, awaiting the pre-op flush (per-op dedup)
        bool written = false;         // this slot's command list has added the buffer to its written set (dedup)
        bool array_member = false;    // an array application of this slot's command list has tracked the buffer
    };
    struct access_tracking
    {
        cc::small_vector<access_slot, 4> slots; // indexed by command_list_slot; SVO for a few concurrent lists
    };
    mutable cc::mutex<access_tracking> _access;

    /// Accumulate one declared `stages`/`access` for `slot` into the next-op state, seeding a fresh state on first touch, without emitting anything.
    /// Call once per binding — a buffer bound several times to the same op declares several times, and `flush_access` then merges them into one barrier.
    /// Returns which firsts this access was, so the command list files the buffer once per op, once per list and once per write.
    /// One lock for all of it: an access is tracked per element of every bound array, so the lock count is the hot cost.
    /// `from_array_application` marks the buffer an array member of this slot's list.
    /// Thread-safe.
    [[nodiscard]] dx12_track_result track_access(sg::command_list_slot slot,
                                                 sg::pipeline_stage_flags stages,
                                                 sg::access_flags access,
                                                 bool from_array_application = false) const;

    /// Flush the accesses declared for `slot` since the last flush and return the single intra-list barrier that satisfies their union; `needed == false` when it is a freebie.
    /// Called once per op, before it, after all its bindings are declared.
    /// Also clears the pending-barrier flag.
    /// Thread-safe.
    [[nodiscard]] sg::access_barrier flush_access(sg::command_list_slot slot) const;

    /// Finalize `slot` when its command list is submitted: just clear the slot, freeing the tracking slot for a future list.
    /// A buffer has no layout to promote or revert, no between-lists state to carry, and needs no barriers.
    /// Thread-safe.
    void finalize_slot(sg::command_list_slot slot) const;

    /// Discard `slot` when its command list is dropped: the recorded work never runs, so just clear the slot.
    /// Identical to `finalize_slot` for a buffer, which has nothing to promote or revert.
    /// Thread-safe.
    void discard_slot(sg::command_list_slot slot) const;

    void set_debug_name(cc::string_view name) const override { set_dx12_debug_name(_resource.Get(), name); }

protected:
    // Release the GPU storage, deferred to epoch retire, when the buffer is expired — see sg::raw_buffer.
    void on_expired() const override;

private:
    // Shared by on_expired() and the destructor: stage the resource + finalizers for deferred deletion.
    // A no-op once already released, so expire()-then-destroy does not double-schedule.
    void release_storage() const;
};

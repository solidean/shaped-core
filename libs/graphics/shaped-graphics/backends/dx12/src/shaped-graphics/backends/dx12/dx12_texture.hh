#pragma once

#include <clean-core/common/utility.hh> // cc::move
#include <clean-core/container/small_vector.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/dx12/dx12_common.hh>
#include <shaped-graphics/backends/dx12/dx12_completion_group.hh> // has_pending_transfer reads the fences
#include <shaped-graphics/backends/dx12/dx12_texture_access.hh>
#include <shaped-graphics/backends/dx12/fwd.hh>
#include <shaped-graphics/barrier/transfer_pin.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/raw_texture.hh>

namespace sg::backend::dx12
{
/// The D3D12_RESOURCE_DESC for a texture of this shape, for its creation and for a heap's requirement query.
[[nodiscard]] D3D12_RESOURCE_DESC texture_resource_desc(sg::texture_description const& desc);

} // namespace sg::backend::dx12

/// DirectX 12 implementation of sg::raw_texture, holding the ID3D12Resource (GPU-resident, default heap), committed or placed.
/// Also owns the per-command-list subresource access tracking that drives layout-transition barriers — see dx12_texture_access.
class sg::backend::dx12::dx12_texture final : public sg::raw_texture
{
public:
    dx12_texture(dx12_context& ctx,
                 sg::epoch created_in,
                 sg::texture_description const& desc,
                 ComPtr<ID3D12Resource> resource,
                 sg::memory_heap_handle heap = nullptr,
                 bool borrowed = false)
      : sg::raw_texture(desc),
        _ctx(ctx),
        _live(ctx_base_of(ctx)),
        _creation_epoch(created_in),
        _resource(cc::move(resource)),
        _heap(cc::move(heap)),
        _borrowed(borrowed),
        _access(subresource_extent_of(desc),
                _heap != nullptr ? sg::texture_layout::undefined : sg::texture_layout::general)
    {
        acquire_completion_groups();
    }

    /// Takes this texture's completion timelines from the context's pool, per its usage flags.
    /// Out of line because dx12_context is incomplete in this header.
    void acquire_completion_groups();

    // Deferred deletion: hands the GPU handle + finalizers to the context, freed once the owning epoch retires.
    // Freeing here would race the GPU still reading it.
    ~dx12_texture() override;


    // The completion timelines this resource's transfers run on — one per direction, fixed for its lifetime.
    // Acquired at construction (out of line, since the context is incomplete here) and only where the usage flags
    // say a transfer is even possible, so a resource that can never be copied costs no fence.
    // Immutable after construction, which is what lets the record path read them with no lock.
    dx12_completion_group_handle _upload_group;
    dx12_completion_group_handle _download_group;

    dx12_context& _ctx;                       // creating context — outlives this texture
    sg::context::live_resource _live;         // counts this resource alive against _ctx, construction to destruction
    sg::epoch _creation_epoch;                // epoch this texture was created in (identity / diagnostics)
    mutable ComPtr<ID3D12Resource> _resource; // mutable: expiry releases it via a const hook
    sg::memory_heap_handle _heap;             // backing heap for a placed texture; null when dedicated

    // Borrowed (externally-owned) storage — a swapchain back buffer owned by DXGI, not us.
    // Released synchronously, since the swapchain waits for the GPU before dropping it, rather than through the epoch's deferred deletion.
    // ResizeBuffers and teardown then see zero outstanding references immediately.
    bool _borrowed = false;

    // Cross-queue sync stamps mirroring dx12_buffer's: they order the async copy queues (ctx.upload / ctx.download) against the direct queue.
    // They only grow, are never reset, and are mutable + atomic.
    // An async texture copy requires the texture in the COMMON layout on the copy queue — a freshly created texture qualifies, one already in a shader/attachment layout must not be async-copied.
    // See libs/graphics/shaped-graphics/docs/concepts/upload.async.md.
    mutable std::atomic<u64> _pending_async_upload_value = 0;   // forward: a later reader waits at submit
    mutable std::atomic<u64> _last_used_submission_token = 0;   // reverse: an async copy defers behind it
    mutable std::atomic<u64> _pending_async_download_value = 0; // forward: a later writer waits at submit

    // Lifetime-only twin of _pending_async_upload_value, for STREAMING transfers.
    // Deliberately separate: the async stamp does double duty as the forward reader wait, and streaming must not
    // buy the deferred-deletion gate at the price of making every later reader wait on it.
    // Deferred deletion gates on the max of the two; command-list access tracking reads only the async one.
    // promote_to_async() is what moves a streaming transfer's value onto the async stamp as well.
    mutable std::atomic<u64> _pending_stream_copy_value = 0;

    // The same, on the download timeline, for a STREAMING readback.
    // Command-list access tracking reads it so a list touching a texture a stream is still reading waits for it,
    // and warns once per stream that it did.
    mutable std::atomic<u64> _pending_stream_download_value = 0;

    // Per-command-list subresource access tracking.
    // Mutable: a texture's shape is fixed, but its tracked GPU state changes as lists record against it.
    // Guarded because concurrent lists may record the same texture.
    // The thin forwarders below return the barriers the command list must emit; dx12 owns barrier tracking and emission.
    mutable cc::mutex<dx12_texture_access> _access;
    /// what this texture's transfers in flight hold in their layout
    mutable cc::mutex<sg::impl::transfer_pin> _transfer_pin;

    /// Accumulate one declared `stages`/`access`/`layout` over `range` for `slot` into the next-op state, emitting no barrier.
    /// Call once per binding; `flush_texture_access` merges them.
    /// Also reports whether this was the op's and the list's first access, under the same lock — see dx12_texture_access::track.
    /// Thread-safe.
    [[nodiscard]] dx12_track_result track_texture_access(sg::command_list_slot slot,
                                                         sg::subresource_range range,
                                                         sg::pipeline_stage_flags stages,
                                                         sg::access_flags access,
                                                         sg::texture_layout layout,
                                                         bool from_array_application = false) const
    {
        return _access.lock([&](dx12_texture_access& t)
                            { return t.track(slot, range, stages, access, layout, from_array_application); });
    }

    /// Flush the accesses declared for `slot` since the last flush and return the per-box barriers to emit before the op; empty means all freebies.
    /// Merges multiple declares of the same box.
    /// Thread-safe.
    [[nodiscard]] cc::small_vector<dx12_subresource_barrier, 4> flush_texture_access(sg::command_list_slot slot) const
    {
        return _access.lock([&](dx12_texture_access& t) { return t.flush(slot); });
    }

    /// Whether any async or streaming transfer of this texture has been enqueued and not yet completed.
    ///
    /// A command list that touches such a texture must not move its layout, even though it waits for the transfer and
    /// therefore runs after it: the debug layer reads submit-call order, and a list's entry barrier is submitted
    /// before the copy of a transfer whose actor has not got to it yet.
    /// Moving the layout there would make that copy name a layout the resource has left.
    [[nodiscard]] bool has_pending_transfer() const
    {
        auto const pending = [](dx12_completion_group_handle const& group, u64 value)
        { return group != nullptr && value != 0 && !group->has_reached(value); };

        return pending(_upload_group, _pending_async_upload_value.load(std::memory_order_acquire))
            || pending(_upload_group, _pending_stream_copy_value.load(std::memory_order_acquire))
            || pending(_download_group, _pending_async_download_value.load(std::memory_order_acquire))
            || pending(_download_group, _pending_stream_download_value.load(std::memory_order_acquire));
    }

    /// A transfer of `range` is about to be enqueued: called before it is stamped, so a list recording meanwhile
    /// either sees no transfer in flight or sees its range.
    void note_transfer(sg::subresource_range const& range) const
    {
        auto const others = has_pending_transfer();
        _transfer_pin.lock([&](sg::impl::transfer_pin& p) { p.note(range, others); });
    }

    /// The layout a list's access to `range` takes while this texture's transfers may be in flight; see sg::impl::transfer_pin.
    [[nodiscard]] sg::texture_layout transfer_layout(sg::subresource_range const& range, sg::texture_layout requested) const
    {
        auto const pending = has_pending_transfer();
        return _transfer_pin.lock([&](sg::impl::transfer_pin const& p)
                                  { return p.layout_for(range, requested, pending); });
    }

    /// The layout `range` is in as of the last submitted command list.
    /// Thread-safe.
    [[nodiscard]] sg::texture_layout current_layout_of(sg::subresource_range range) const
    {
        return _access.lock([&](dx12_texture_access& t) { return t.current_layout_of(range); });
    }

    /// Finalize `slot` at submit: its layouts become the current ones, and the transitions returned are the entry
    /// barriers the caller executes from a command list prepended to that same submit.
    /// Thread-safe, and called in submission order.
    [[nodiscard]] cc::small_vector<dx12_subresource_barrier, 4> finalize_slot(sg::command_list_slot slot) const
    {
        return _access.lock([&](dx12_texture_access& t) { return t.finalize(slot); });
    }

    /// Discard `slot` at drop: the recorded work never runs, so just clear the slot.
    /// Thread-safe.
    void discard_slot(sg::command_list_slot slot) const
    {
        _access.lock([&](dx12_texture_access& t) { t.discard(slot); });
    }


    void set_debug_name(cc::string_view name) const override { set_dx12_debug_name(_resource.Get(), name); }

protected:
    // Release the GPU storage, deferred to epoch retire, when the texture is expired — see sg::raw_texture.
    void on_expired() const override;

private:
    // Shared by on_expired() and the destructor: stage the resource + finalizers for deferred deletion.
    // A no-op once already released, so expire()-then-destroy does not double-schedule.
    void release_storage() const;
};

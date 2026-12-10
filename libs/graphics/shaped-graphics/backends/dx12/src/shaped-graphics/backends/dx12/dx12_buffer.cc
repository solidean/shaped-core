// dx12_buffer: GPU buffer creation, committed and placed, plus the deferred-deletion destructor.
// The buffer type is otherwise header-only (ctor + fields).

#include <clean-core/common/profiling.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_memory_heap.hh>
#include <shaped-graphics/backends/dx12/dx12_runtime.hh>
#include <shaped-graphics/exceptions.hh>

namespace sg::backend::dx12
{
sg::context& ctx_base_of(dx12_context& ctx)
{
    return ctx;
}

D3D12_RESOURCE_DESC buffer_resource_desc(isize size_in_bytes, sg::buffer_usages usage, bool is_marked)
{
    CC_ASSERT(size_in_bytes > 0, "buffer resource desc requires a positive size");

    D3D12_RESOURCE_DESC desc = {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    // A CBV spans whole 256-byte units, so a constants buffer of any size must reach the end of the last one it starts.
    auto const width
        = usage.has(sg::buffer_usage::constants_buffer) ? (size_in_bytes + 255) & ~isize(255) : size_in_bytes;
    desc.Width = UINT64(width);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR; // required for buffers
    // Only a UAV (read-write storage) needs a creation flag; SRV / CBV / VBV / IBV / copy / indirect are all allowed by default on a D3D12 buffer.
    // Acceleration-structure *storage* is a UAV-flavored buffer too, since D3D12 requires ALLOW_UNORDERED_ACCESS for it.
    // It must also be *created* in the RAYTRACING_ACCELERATION_STRUCTURE state — see accel_structure_initial_state and the dx12_context create path.
    bool const needs_uav
        = usage.has(sg::buffer_usage::readwrite_buffer) || usage.has(sg::buffer_usage::accel_structure_storage);
    desc.Flags = needs_uav ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;
    // Enhanced barriers mark an acceleration structure's buffer with a flag of its own, which a micromap array must
    // carry beside the UAV flag, and so must a structure a refit reads and writes.
    // The debug layer refuses a refit without it once a barrier has named the structure, on the system runtime too.
    if (usage.has(sg::buffer_usage::accel_structure_storage) && (marks_acceleration_structures() || is_marked))
        desc.Flags |= D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE;
    return desc;
}

dx12_track_result dx12_buffer::track_access(sg::command_list_slot slot,
                                            sg::pipeline_stage_flags stages,
                                            sg::access_flags access,
                                            bool from_array_application) const
{
    return _access.lock(
        [&](access_tracking& t) -> dx12_track_result
        {
            int const i = int(slot);
            CC_ASSERT(i >= 0, "track_access with an invalid command_list_slot");
            while (t.slots.size() <= i)
                t.slots.push_back(access_slot{});
            auto& e = t.slots[i];
            e.active = true; // a fresh state on first touch (access_slot{} default); no between-lists seed
            auto const held_write = e.state.has_curr_writes() || e.state.has_pending_layout_change();
            e.state.declare(stages, access); // accumulate only — layout defaults to general (buffers never transition)

            auto const writes = sg::is_unordered_write(access);
            auto const result = dx12_track_result{.first_this_op = !e.pending_barrier,
                                                  .first_this_list = !e.recorded,
                                                  .first_write_this_list = writes && !e.written,
                                                  .member_write = writes && e.array_member,
                                                  .held_write = held_write};
            e.pending_barrier = true;
            e.recorded = true;
            e.written = e.written || writes;
            e.array_member = e.array_member || from_array_application;
            return result;
        });
}

sg::access_barrier dx12_buffer::flush_access(sg::command_list_slot slot) const
{
    return _access.lock(
        [&](access_tracking& t) -> sg::access_barrier
        {
            // Only ever called for a slot that was just declared (so it exists and is active).
            int const i = int(slot);
            CC_ASSERT(i < t.slots.size() && t.slots[i].active, "flush_access of a buffer this list never declared");
            t.slots[i].pending_barrier = false; // this op's declares are being flushed
            return t.slots[i].state.flush();
        });
}


void dx12_buffer::finalize_slot(sg::command_list_slot slot) const
{
    _access.lock(
        [&](access_tracking& t)
        {
            // Only ever called for a buffer this list touched, since track_access set the slot active — see the command list's submit path.
            // A buffer has no layout and no between-lists state, so finalize just frees the slot; its state is discarded, not carried.
            int const i = int(slot);
            CC_ASSERT(i < t.slots.size() && t.slots[i].active, "finalize of a buffer this list never touched");
            CC_ASSERT(!t.slots[i].state.has_pending_declares(), "a declared access was never flushed by a GPU op");
            t.slots[i] = access_slot{}; // clears active + recorded + pending_barrier + written + state
        });
}

void dx12_buffer::discard_slot(sg::command_list_slot slot) const
{
    _access.lock(
        [&](access_tracking& t)
        {
            // Like finalize, only ever called for a buffer this list touched (its slot is active).
            int const i = int(slot);
            CC_ASSERT(i < t.slots.size() && t.slots[i].active, "discard of a buffer this list never touched");
            t.slots[i] = access_slot{}; // clears active + recorded + pending_barrier + written + state
        });
}

void dx12_buffer::acquire_completion_groups()
{
    // Only where a transfer can actually happen: a buffer with neither copy usage can never be stamped, so a fence
    // for it would sit at zero forever.
    if (usage().has(sg::buffer_usage::copy_dst))
        _upload_group = _ctx._group_pool.acquire();
    if (usage().has(sg::buffer_usage::copy_src))
        _download_group = _ctx._group_pool.acquire();
}

void dx12_buffer::release_storage() const
{
    // Stage the GPU handle + finalizers for deletion once the current epoch retires.
    // An empty buffer (null resource) with no finalizers owns nothing GPU-side, and an already-released one no-ops here.
    if (_resource || !_finalizers.empty())
    {
        dx12_expiring_resource expiring;
        expiring.resource = cc::move(_resource);
        expiring.finalizers = cc::move(_finalizers);
        // Gate release on the async copy queue too: an in-flight upload to this buffer may still reference the resource after its epoch has retired on the direct queue.
        // This is the buffer's highest pending async value, and deferred deletion holds the resource until the copy fence reaches it.
        // Both stamps live on the upload timeline, so the gate is one value on one group.
        expiring.copy_wait = dx12_group_value{
            _upload_group, cc::max(_pending_async_upload_value.load(std::memory_order_acquire),
                                   cc::max(_pending_stream_copy_value.load(std::memory_order_acquire),
                                           _pending_region_stream_copy_value.load(std::memory_order_acquire)))};
        _ctx.schedule_deferred_deletion(cc::move(expiring));
    }
}

void dx12_buffer::on_expired() const
{
    release_storage();
}

dx12_buffer::~dx12_buffer()
{
    // a pending upload no list waits on can never be read now, so its context waits on nothing (upload_contexts.hh)
    if (_upload_group != nullptr)
        _upload_group->contexts.release_unawaited(_upload_group->awaited_value.load(std::memory_order_acquire));
    release_storage();
} // no-op if expire() already released the storage

sg::raw_buffer_handle dx12_context::create_marked_structure_storage(isize size_in_bytes, sg::allocation_info const& alloc)
{
    CC_ASSERT(alloc.scope == sg::lifetime_scope::persistent, "structure storage must be a persistent allocation");
    auto created = create_dx12_buffer(size_in_bytes, sg::buffer_usage::accel_structure_storage, alloc, true);
    if (!created.has_value())
    {
        if (is_device_lost())
            throw sg::device_lost_exception(device_loss_reason());
        throw sg::allocation_exception("persistent buffer allocation failed", size_in_bytes, created.error());
    }
    _stats.add(sg::stat::buffers_created);
    return cc::move(created.value());
}

cc::result<dx12_buffer_handle> dx12_context::create_dx12_buffer(isize size_in_bytes,
                                                                sg::buffer_usages usage,
                                                                sg::allocation_info const& alloc,
                                                                bool is_marked,
                                                                D3D12_HEAP_TYPE heap_type)
{
    CC_ASSERT(heap_type == D3D12_HEAP_TYPE_DEFAULT || !alloc.is_placed(), "a placed buffer lives in its heap's type");
    // sg tracks no VRAM usage of its own — only the budgets you SET, never the bytes you took — so these are the
    // first numbers that say how much a program actually allocated.
    CC_RECORD_ACCUM("sg.buffer.bytes_allocated", cc::rec::unit_bytes, size_in_bytes);

    CC_ASSERT(size_in_bytes >= 0, "buffer size must be non-negative");
    if (usage.has(sg::buffer_usage::accel_structure_build_input))
        warm_up_builder();

    ComPtr<ID3D12Resource> resource;
    sg::memory_heap_handle heap_handle; // held by the buffer for a placed resource; null when dedicated
    auto pooled = cc::optional<dx12_placed_pool::key>();
    auto committed_bytes = i64(0);

    // Empty buffer: no allocation (D3D12 rejects a zero-width resource); null is the representation.
    if (size_in_bytes > 0)
    {
        D3D12_RESOURCE_DESC const desc = buffer_resource_desc(size_in_bytes, usage, is_marked);

        // Created in COMMON: buffer copies rely on D3D12 implicit state promotion/decay (a buffer is
        // promoted from COMMON to COPY_DEST / COPY_SOURCE on use and decays back at ExecuteCommandLists),
        // so no explicit barriers are recorded for transfers.
        // Exception: acceleration-structure storage MUST be created in the RAYTRACING_ACCELERATION_STRUCTURE
        // state and stays there for its whole life (D3D12 forbids transitioning an AS resource); the build's
        // accel_write/accel_read barriers are same-state UAV-style ordering, not layout transitions.
        D3D12_RESOURCE_STATES const initial_state = usage.has(sg::buffer_usage::accel_structure_storage)
                                                      ? D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE
                                                      : D3D12_RESOURCE_STATE_COMMON;
        // The acceleration-structure flag survives only the creation calls of enhanced barriers, which take no state.
        auto const is_flagged_structure = (desc.Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE) != 0;
        ComPtr<ID3D12Device10> device10;
        if (is_flagged_structure)
            if (HRESULT hr = _device.As(&device10); FAILED(hr) || device10 == nullptr)
                return dx12_error(FAILED(hr) ? hr : E_NOINTERFACE, "the device has no ID3D12Device10");
        auto const desc1 = D3D12_RESOURCE_DESC1{.Dimension = desc.Dimension,
                                                .Alignment = desc.Alignment,
                                                .Width = desc.Width,
                                                .Height = desc.Height,
                                                .DepthOrArraySize = desc.DepthOrArraySize,
                                                .MipLevels = desc.MipLevels,
                                                .Format = desc.Format,
                                                .SampleDesc = desc.SampleDesc,
                                                .Layout = desc.Layout,
                                                .Flags = desc.Flags};
        if (alloc.is_placed())
        {
            // Placed: sub-allocate into the caller's heap at the offset its allocator picked.
            auto const dx_heap = std::dynamic_pointer_cast<dx12_memory_heap const>(alloc.heap);
            CC_ASSERT(dx_heap != nullptr, "memory_heap is not a dx12 memory_heap");
            CC_ASSERT(dx_heap->_heap != nullptr, "cannot place a buffer into an empty (size 0) heap");
            CC_ASSERT(alloc.offset >= 0, "placement offset must be non-negative");
            CC_ASSERT(alloc.offset + size_in_bytes <= dx_heap->size_in_bytes(), "placement exceeds the heap");
            if (alloc.scope == sg::lifetime_scope::transient)
            {
                pooled = dx12_placed_pool::key{.heap = dx_heap->_heap.Get(),
                                               .offset = u64(alloc.offset),
                                               .desc = desc,
                                               .state = initial_state};
                resource = _placed_pool->take(pooled.value());
                if (resource != nullptr)
                    CC_RECORD_ACCUM("sg.transient.reused", cc::rec::unit_count, 1);
            }
            if (resource == nullptr && is_flagged_structure)
            {
                if (HRESULT hr = device10->CreatePlacedResource2(dx_heap->_heap.Get(), UINT64(alloc.offset), &desc1,
                                                                 D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, 0, nullptr,
                                                                 IID_PPV_ARGS(&resource));
                    FAILED(hr))
                    return dx12_error(hr, "ID3D12Device10::CreatePlacedResource2 failed");
            }
            if (resource == nullptr && !is_flagged_structure)
                if (HRESULT hr = _device->CreatePlacedResource(dx_heap->_heap.Get(), UINT64(alloc.offset), &desc,
                                                               initial_state, nullptr, IID_PPV_ARGS(&resource));
                    FAILED(hr))
                    return dx12_error(hr, "ID3D12Device::CreatePlacedResource failed");
            heap_handle = alloc.heap;
        }
        else
        {
            // Dedicated: a committed resource owns its own allocation, which counts into ctx.metrics.committed_memory().
            // The acceleration-structure flag changes no size, and the query takes no flag only the enhanced calls know.
            auto sized = desc;
            sized.Flags &= ~D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE;
            committed_bytes = i64(_device->GetResourceAllocationInfo(0, 1, &sized).SizeInBytes);
            D3D12_HEAP_PROPERTIES heap = {};
            heap.Type = heap_type;
            if (is_flagged_structure)
            {
                if (HRESULT hr = device10->CreateCommittedResource3(&heap, D3D12_HEAP_FLAG_NONE, &desc1,
                                                                    D3D12_BARRIER_LAYOUT_UNDEFINED, nullptr, nullptr, 0,
                                                                    nullptr, IID_PPV_ARGS(&resource));
                    FAILED(hr))
                    return dx12_error(hr, "ID3D12Device10::CreateCommittedResource3 failed");
            }
            if (!is_flagged_structure)
                if (HRESULT hr = _device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state,
                                                                  nullptr, IID_PPV_ARGS(&resource));
                    FAILED(hr))
                    return dx12_error(hr, "ID3D12Device::CreateCommittedResource failed");
        }
    }

    auto kept = pooled.has_value() ? resource : nullptr;
    auto kept_heap = pooled.has_value() ? heap_handle : nullptr;
    auto buffer = std::make_shared<dx12_buffer>(*this, current_epoch(), size_in_bytes, usage, cc::move(resource),
                                                cc::move(heap_handle));
    if (committed_bytes > 0)
        sg::impl::count_committed(_committed_memory, *buffer, committed_bytes);
    if (pooled.has_value())
        buffer->add_finalizer(give_back_to_pool(pooled.value(), cc::move(kept), cc::move(kept_heap)));

    // A transient buffer is auto-expired when its epoch advances: register it so advance_epoch can flip
    // it (see dx12_epoch.cc). Weak, so holding the registration never keeps the buffer alive.
    if (alloc.scope == sg::lifetime_scope::transient)
        _transient_expiring.lock([&](cc::vector<std::weak_ptr<sg::raw_buffer const>>& v) { v.push_back(buffer); });

    return dx12_buffer_handle(cc::move(buffer));
}

cc::result<sg::rebar_allocation> dx12_context::create_dx12_rebar_buffer(isize size_in_bytes, sg::buffer_usages usage)
{
#if SG_HAS_AGILITY
    CC_ASSERT(_gpu_upload_heap, "a rebar buffer needs a GPU upload heap");
    auto created = create_dx12_buffer(size_in_bytes, usage, sg::allocation_info{}, false, D3D12_HEAP_TYPE_GPU_UPLOAD);
    if (!created.has_value())
        return cc::error(cc::move(created).error());
    auto out = sg::rebar_allocation{.buffer = created.value()};
    if (created.value()->_resource == nullptr)
        return out;
    // An empty read range: the CPU never reads it, and the mapping lasts until the resource is released.
    auto const no_reads = D3D12_RANGE{.Begin = 0, .End = 0};
    void* mapped = nullptr;
    if (HRESULT hr = created.value()->_resource->Map(0, &no_reads, &mapped); FAILED(hr))
        return dx12_error(hr, "ID3D12Resource::Map (rebar buffer) failed");
    out.mapped = static_cast<byte*>(mapped);
    return out;
#else
    (void)size_in_bytes;
    (void)usage;
    return cc::error("a rebar buffer needs the Agility SDK's GPU upload heap");
#endif
}
} // namespace sg::backend::dx12

// dx12_command_list: construction, access tracking, compute / ray-tracing / transfer / copy recording, plus submission and drop.
// Raster and query recording live in dx12_command_list.raster.cc / dx12_command_list.queries.cc.
// Allocators are epoch-gated, recycled once the epoch retires — see libs/graphics/shaped-graphics/docs/concepts/epochs.md.

#include <clean-core/common/assertf.hh>
#include <clean-core/common/log.hh>
#include <clean-core/common/profiling.hh>
#include <clean-core/math/bit.hh>
#include <clean-core/string/print.hh>
#include <clean-core/string/string.hh>
#include <shaped-graphics/backends/dx12/dx12_barrier.hh>
#include <shaped-graphics/backends/dx12/dx12_binding_group.hh>
#include <shaped-graphics/backends/dx12/dx12_binding_group_layout.hh>
#include <shaped-graphics/backends/dx12/dx12_compute_pipeline.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_format.hh>
#include <shaped-graphics/backends/dx12/dx12_pipeline_layout.hh>
#include <shaped-graphics/backends/dx12/dx12_raytracing_pipeline.hh>
#include <shaped-graphics/backends/dx12/dx12_raytracing_shader_table.hh>
#include <shaped-graphics/backends/dx12/dx12_texture.hh>
#include <shaped-graphics/backends/dx12/dx12_texture_copy.hh>
#include <shaped-graphics/barrier/access_inference.hh>
#include <shaped-graphics/binding/reserved_bindings.hh>
#include <shaped-graphics/exceptions.hh>

namespace sg::backend::dx12
{
dx12_command_list::dx12_command_list(dx12_context& ctx,
                                     sg::epoch created_in,
                                     sg::command_list_slot slot,
                                     D3D12_COMMAND_LIST_TYPE queue,
                                     ComPtr<ID3D12CommandAllocator> allocator,
                                     ComPtr<ID3D12GraphicsCommandList> list)
  : sg::command_list(ctx, created_in),
    _ctx(ctx),
    _slot(slot),
    _queue(queue),
    _allocator(cc::move(allocator)),
    _list(cc::move(list))
{
}

namespace
{
/// Folds one timeline's completion value into a list's wait set: raise the entry that shares its group, or add one.
/// Waits on different timelines cannot be merged — each group is its own — so the set grows with the
/// number of distinct resources the list touches that actually have a transfer pending, which is small.
/// A value the fence has already reached is no wait at all: the fence only moves forward, and a list submitted after
/// that is seen runs after the transfer finished.
/// Skipping it is what keeps the set small, since a resource keeps the value of its last transfer forever.
void fold_group_wait(cc::vector<sg::backend::dx12::dx12_group_value>& waits,
                     sg::backend::dx12::dx12_group_value const& wait)
{
    if (wait.has_reached())
        return;
    for (auto& existing : waits)
        if (existing.try_raise_to(wait))
            return;
    waits.push_back(wait);
}
} // namespace

namespace
{
/// Fold a STREAMING transfer's value into a list's wait set, warning the first time it makes a list wait.
///
/// A list that touches a resource a stream is still filling waits for it, which is what makes a stream as safe as an
/// async transfer rather than a documented data race.
/// The wait is the caller's cue: it stalls the list until the whole transfer lands, so it says so once per stream —
/// unless promote_to_async has already declared the wait intended.
template <class Resource>
void fold_stream_wait(cc::vector<sg::backend::dx12::dx12_group_value>& waits,
                      sg::backend::dx12::dx12_group_value const& wait,
                      Resource const& resource)
{
    if (wait.group == nullptr || wait.value == 0)
        return;
    // Only a stream still in flight stalls this list, so only that is worth saying.
    if (!wait.group->has_reached(wait.value) && resource->claim_stream_wait_warning(wait.value))
        CC_LOG_WARNING("a command list is waiting on an in-flight streaming transfer, which stalls it until the whole "
                       "transfer lands. Wait on the stream handle yourself before using the resource, or call "
                       "promote_to_async on it if the wait is what you want");
    fold_group_wait(waits, wait);
}
} // namespace

void dx12_command_list::bind_software_trace(dx12_pipeline_layout const& layout,
                                            cc::span<dx12_binding_group const* const> groups,
                                            bool is_graphics)
{
    // each unbounded binding array's length, from the group bound at its slot
    if (layout.array_lengths_root_param >= 0)
    {
        u32 lengths[sg::impl::array_lengths_capacity] = {};
        for (isize g = 0; g < groups.size() && g < layout.length_bases.size(); ++g)
            if (groups[g] != nullptr && layout.length_bases[g] >= 0)
                lengths[layout.length_bases[g]] = groups[g]->unbounded_length;
        if (is_graphics)
            _list->SetGraphicsRoot32BitConstants(UINT(layout.array_lengths_root_param),
                                                 UINT(sg::impl::array_lengths_capacity), lengths, 0);
        else
            _list->SetComputeRoot32BitConstants(UINT(layout.array_lengths_root_param),
                                                UINT(sg::impl::array_lengths_capacity), lengths, 0);
    }
    if (layout.software_pool_root_param < 0)
        return;
    u32 roots[sg::impl::software_trace_roots] = {};
    for (isize g = 0; g < groups.size(); ++g)
        if (groups[g] != nullptr)
            for (isize k = 0; k < groups[g]->acceleration_roots.size(); ++k)
            {
                auto const at = layout.acceleration_bases[g] + k;
                CC_ASSERT(at < sg::impl::software_trace_roots, "a pipeline traces at most 16 acceleration members in "
                                                               "software");
                roots[at] = groups[g]->acceleration_roots[k];
            }
    auto const address = _ctx._software_pool.storage().gpu_address;
    if (is_graphics)
    {
        _list->SetGraphicsRootShaderResourceView(UINT(layout.software_pool_root_param), address);
        _list->SetGraphicsRoot32BitConstants(UINT(layout.software_roots_root_param),
                                             UINT(sg::impl::software_trace_roots), roots, 0);
    }
    else
    {
        _list->SetComputeRootShaderResourceView(UINT(layout.software_pool_root_param), address);
        _list->SetComputeRoot32BitConstants(UINT(layout.software_roots_root_param),
                                            UINT(sg::impl::software_trace_roots), roots, 0);
    }
}

void dx12_command_list::bind_sampler_tables(dx12_pipeline_layout const& layout, bool is_graphics)
{
    for (auto const& t : layout.sampler_tables)
    {
        auto const at = _ctx._sampler_heap.gpu_at(t.heap_offset);
        if (is_graphics)
            _list->SetGraphicsRootDescriptorTable(UINT(t.root_param), at);
        else
            _list->SetComputeRootDescriptorTable(UINT(t.root_param), at);
    }
}

void dx12_command_list::bind_debug_window(dx12_pipeline_layout const& layout,
                                          sg::impl::pipeline_footprint const& footprint,
                                          bool is_graphics)
{
    if (layout.debug_root_param < 0)
        return;
    auto const window = std::dynamic_pointer_cast<dx12_buffer const>(
        _ctx.debug_windows().window_for_recording(!footprint.debug_stages().is_empty()));
    CC_ASSERT(window != nullptr, "the debug window is not a dx12 buffer");
    // declared by each op that runs with it bound (declare_group_accesses), as a bound group is
    _bound_debug_window = window;
    if (is_graphics)
        _list->SetGraphicsRootUnorderedAccessView(UINT(layout.debug_root_param), window->gpu_virtual_address());
    else
        _list->SetComputeRootUnorderedAccessView(UINT(layout.debug_root_param), window->gpu_virtual_address());
}

sg::impl::member_track dx12_command_list::track_buffer_access(dx12_buffer_handle const& buffer,
                                                              sg::pipeline_stage_flags stages,
                                                              sg::access_flags access,
                                                              bool from_array_application)
{
    if (buffer->_resource == nullptr)
        return {}; // empty (size 0) buffer: no GPU storage, nothing to order

    // A frozen buffer's writes are all ordered before this list, by the ExecuteCommandLists boundary its freeze crossed.
    // Nothing writes it any more, so a read needs no barrier, no transfer wait and no entry in this list's sets.
    if (buffer->is_frozen())
    {
        CC_ASSERT(!sg::has_write_access(access), "a command list writes a frozen buffer, which nothing may write");
        return {};
    }
    CC_ASSERT(!sg::has_write_access(access) || !buffer->freezing().is_declared(), "a command list writes a frozen "
                                                                                  "buffer, which nothing may write");

    // Accumulate the access; no barrier yet.
    // Declaring rather than flushing here is what lets a buffer bound several times to one op merge into a single barrier with the union of its stages/access.
    // flush_barriers() does the merge just before the op.
    // The firsts file the buffer once each: for that flush, for finalization and the reverse async-upload stamp at submit, and for the download waits a write owes.
    // The transfer waits themselves are folded at submit, from those sets, so a transfer enqueued after this access is still waited on.
    auto const tracked = buffer->track_access(slot(), stages, access, from_array_application);
    if (tracked.first_this_op)
        _pending_barrier_buffers.push_back(buffer);
    if (tracked.first_this_list)
        _touched_buffers.push_back(buffer);
    if (tracked.first_write_this_list)
        _written_buffers.push_back(buffer);
    if (tracked.member_write)
        ++_member_writes;
    return {.held_write = tracked.held_write};
}

sg::impl::member_track dx12_command_list::track_texture_access(dx12_texture_handle const& texture,
                                                               sg::subresource_range range,
                                                               sg::pipeline_stage_flags stages,
                                                               sg::access_flags access,
                                                               sg::texture_layout layout,
                                                               bool from_array_application)
{
    if (texture->_resource == nullptr)
        return {}; // no GPU storage, nothing to order

    // A frozen texture stays in its layout, so a read in it is ordered by its freeze as a frozen buffer's is.
    // A texture frozen in `general` is read there whatever layout the access names, since that layout serves them all.
    auto const& freezing = texture->freezing();
    if (freezing.is_declared())
    {
        CC_ASSERT(!sg::has_write_access(access), "a command list writes a frozen texture, which nothing may write");
        CC_ASSERTF(layout == freezing.layout() || freezing.layout() == sg::texture_layout::general,
                   "a command list reads a texture frozen in layout {} in layout {}", u32(freezing.layout()),
                   u32(layout));
        if (freezing.is_frozen())
            return {};
        layout = freezing.layout();
    }

    // Accumulate the access over the range; no barrier yet.
    // Declaring rather than flushing here is what lets a texture bound several times to one op merge its declares into one barrier per subresource box.
    // flush_barriers() does the merge just before the op.
    // As for a buffer, the firsts file the texture once each, and the transfer waits are folded at submit from those sets.

    // The subresources a transfer in flight covers stay in its layout where this access allows: see sg::impl::transfer_pin.
    layout = texture->transfer_layout(range, layout);

    auto const tracked = texture->track_texture_access(slot(), range, stages, access, layout, from_array_application);
    if (tracked.first_this_op)
        _pending_barrier_textures.push_back(texture);
    if (tracked.first_this_list)
        _touched_textures.push_back(texture);
    if (tracked.member_write)
        ++_member_writes;
    return {.held_write = tracked.held_write};
}

namespace
{
/// Tells an upload's timeline that this list waits on `wait`, so the actor copies it even if every handle to the
/// destination is gone by the time it gets there — see dx12_completion_group::awaited_value.
/// Stamped while this list still holds the resource, which is what makes the actor's reading of it exact.
void note_awaited(sg::backend::dx12::dx12_group_value const& wait)
{
    if (wait.is_pending() && !wait.group->has_reached(wait.value))
        sg::backend::dx12::stamp_max(wait.group->awaited_value, wait.value);
}
} // namespace

void dx12_command_list::fold_transfer_waits()
{
    // Every touched resource owes the upload a transfer is still making.
    // A buffer owes a readback only when this list writes it, since two reads never conflict.
    // A texture owes it whatever this list does: its entry barrier can change the layout the copy queue is still reading.
    for (auto const& buffer : _touched_buffers)
    {
        auto const upload = dx12_group_value{buffer->_upload_group,
                                             buffer->_pending_async_upload_value.load(std::memory_order_acquire)};
        auto const stream = dx12_group_value{buffer->_upload_group,
                                             buffer->_pending_stream_copy_value.load(std::memory_order_acquire)};
        note_awaited(upload);
        note_awaited(stream);
        fold_group_wait(_required_copy_waits, upload);
        fold_stream_wait(_required_copy_waits, stream, buffer);
    }
    for (auto const& buffer : _written_buffers)
    {
        fold_group_wait(_required_download_waits,
                        {buffer->_download_group, buffer->_pending_async_download_value.load(std::memory_order_acquire)});
        fold_stream_wait(
            _required_download_waits,
            {buffer->_download_group, buffer->_pending_stream_download_value.load(std::memory_order_acquire)}, buffer);
    }
    for (auto const& texture : _touched_textures)
    {
        auto const upload = dx12_group_value{texture->_upload_group,
                                             texture->_pending_async_upload_value.load(std::memory_order_acquire)};
        auto const stream = dx12_group_value{texture->_upload_group,
                                             texture->_pending_stream_copy_value.load(std::memory_order_acquire)};
        note_awaited(upload);
        note_awaited(stream);
        fold_group_wait(_required_copy_waits, upload);
        fold_stream_wait(_required_copy_waits, stream, texture);
        fold_group_wait(
            _required_download_waits,
            {texture->_download_group, texture->_pending_async_download_value.load(std::memory_order_acquire)});
        fold_stream_wait(
            _required_download_waits,
            {texture->_download_group, texture->_pending_stream_download_value.load(std::memory_order_acquire)}, texture);
    }
}

void dx12_command_list::forget_bind_state()
{
    _bound_pipeline_layout = nullptr;
    _bound_groups.clear();
    _bound_footprint = nullptr;
    _bound_footprint_owner = nullptr;
    _bound_raster_layout = nullptr;
    _bound_raster_groups.clear();
    _bound_vertex_buffers.clear();
    _bound_index_buffer = nullptr;
}

void dx12_command_list::flush_barriers()
{
    _skip_guard.check(_member_writes);

    // Flush every resource whose access was declared since the last flush.
    // Flushing here rather than per declare merges the several declares of a resource bound more than once to this op into one barrier carrying the union of stages/access.
    // Each resource appears at most once here (track_* enqueues it only on the first binding this op), so each is flushed exactly once.
    auto global = make_empty_global_barrier();
    auto has_global = false;
    for (auto const& b : _pending_barrier_buffers)
        if (auto const bar = b->flush_access(slot()); bar.needed)
        {
            auto const barrier = make_buffer_barrier(b->_resource.Get(), bar);
            if (_global_barrier_buffers.contains(b.get()))
            {
                merge_into_global_barrier(global, barrier);
                has_global = true;
            }
            else
                _pending_buffer_barriers.push_back(barrier);
        }
    _global_barrier_buffers.clear();
    for (auto const& t : _pending_barrier_textures)
        for (auto const& sb : t->flush_texture_access(slot()))
            _pending_texture_barriers.push_back(make_texture_barrier(t->_resource.Get(), sb.range, sb.barrier));
    _pending_barrier_buffers.clear();
    _pending_barrier_textures.clear();

    auto const globals
        = has_global ? cc::span<D3D12_GLOBAL_BARRIER const>(&global, 1) : cc::span<D3D12_GLOBAL_BARRIER const>();
    count_barriers(_stats, _pending_buffer_barriers, _pending_texture_barriers, globals);
    submit_barriers(_list.Get(), _pending_buffer_barriers, _pending_texture_barriers, globals);
    _pending_buffer_barriers.clear();
    _pending_texture_barriers.clear();
}

void dx12_command_list::transition_texture_layout(sg::raw_texture_handle texture,
                                                  sg::texture_layout layout,
                                                  cc::optional<sg::subresource_range> const& range)
{
    auto const t = std::dynamic_pointer_cast<dx12_texture const>(texture);
    CC_ASSERT(t != nullptr, "texture is not a dx12 texture");
    CC_ASSERT(!t->is_expired(), "ensure_layout uses a transient texture past its epoch (expired)");

    // No stages and no access: this asks for a layout and nothing else, so the state machine sees a pure layout
    // change and the barrier it produces carries the transition alone.
    auto const whole = sg::subresource_range::whole(subresource_extent_of(t->description()));
    track_texture_access(t, range.has_value() ? range.value() : whole, {}, {}, layout);
    flush_barriers();
}

void dx12_command_list::freeze_texture_layout(sg::raw_texture_handle texture,
                                              sg::texture_layout layout,
                                              sg::pipeline_stage_flags stages,
                                              sg::access_flags access)
{
    auto const t = std::dynamic_pointer_cast<dx12_texture const>(texture);
    CC_ASSERT(t != nullptr, "texture is not a dx12 texture");
    track_texture_access(t, sg::subresource_range::whole(subresource_extent_of(t->description())), stages, access,
                         layout);
    flush_barriers();
}

void dx12_command_list::touch_for_freeze(sg::raw_buffer_handle const& buffer)
{
    // Declares nothing, so no barrier comes of it, and files the buffer for the transfer waits folded at submit.
    auto const b = std::dynamic_pointer_cast<dx12_buffer const>(buffer);
    CC_ASSERT(b != nullptr, "buffer is not a dx12 buffer");
    (void)track_buffer_access(b, {}, {});
    flush_barriers();
}

void dx12_command_list::transition_texture_to(dx12_texture_handle const& texture, sg::texture_layout layout)
{
    CC_ASSERT(texture != nullptr, "transition_texture_to: texture is null");
    // A pure layout transition: no destination stage/access (the consumer is outside this queue's timeline,
    // e.g. Present). track_texture_access reads the tracked source state to build the barrier, so this
    // composes with whatever layout the frame's render pass left the texture in.
    auto const whole = sg::subresource_range::whole(subresource_extent_of(texture->description()));
    track_texture_access(texture, whole, {}, {}, layout);
    flush_barriers();
}

void dx12_command_list::compute_bind_pipeline(sg::compute_pipeline const& pipeline)
{
    keep_bound(pipeline.weak_from_this().lock());
    auto const* dp = dynamic_cast<dx12_compute_pipeline const*>(&pipeline);
    CC_ASSERT(dp != nullptr, "compute_pipeline is not a dx12 compute_pipeline");

    // The shader-visible heaps must be set before any root descriptor table is bound — one CBV/SRV/UAV
    // heap and one SAMPLER heap (D3D12 allows at most one of each bound at a time).
    ID3D12DescriptorHeap* heaps[] = {_ctx._descriptor_heap.heap.Get(), _ctx._sampler_heap.heap.Get()};
    _list->SetDescriptorHeaps(2, heaps);
    _descriptor_heaps_set = true;
    _list->SetComputeRootSignature(dp->layout->root_signature.Get());
    _list->SetPipelineState(dp->pipeline_state.Get());
    bind_sampler_tables(*dp->layout, false);
    bind_debug_window(*dp->layout, pipeline.footprint(), false);

    // The pipeline layout supplies each slot's root-parameter indices for bind_group; reset the per-slot
    // bound groups to one nullptr per group slot (a new pipeline may have a different slot count).
    _bound_pipeline_layout = dp->layout.get();
    _bound_groups.clear_resize_to_filled(_bound_pipeline_layout->groups.size(), nullptr);
    _bound_footprint = &pipeline.footprint();
    _bound_footprint_owner = &pipeline;
}

void dx12_command_list::compute_bind_group(int group_index, sg::binding_group const& group)
{
    keep_bound(group.weak_from_this().lock());
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a compute pipeline before binding groups");
    CC_ASSERT(group_index >= 0 && group_index < int(_bound_groups.size()),
              "binding-group slot out of range for the bound pipeline "
              "layout");

    auto const* dg = dynamic_cast<dx12_binding_group const*>(&group);
    CC_ASSERT(dg != nullptr, "binding_group is not a dx12 binding_group");

    // Transient expiry tripwire: a transient group's descriptor slots are recycled after its epoch, so
    // binding one past that epoch would point the table at another epoch's descriptors.
    CC_ASSERT(!(dg->transient && dg->creation_epoch != _ctx.current_epoch()),
              "transient binding_group used past its epoch (its descriptors have been recycled)");

    // The group's own schema must match what the pipeline layout declared at this slot (same root-signature
    // table shape), otherwise the descriptor tables below would be bound against the wrong parameters.
    auto const& gslot = _bound_pipeline_layout->groups[group_index];
    CC_ASSERTF(dg->layout == gslot.layout, "{}",
               sg::impl::describe_layout_mismatch(group_index, gslot.layout.get(), dg->layout.get()));
    // A layout whose bindings name a descriptor set may only be bound at that one slot.
    auto const pinned = dg->layout->group_index();
    CC_ASSERTF(!pinned.has_value() || pinned.value() == u32(group_index),
               "binding_group is pinned to group index {} by its bindings and cannot be bound at slot {}",
               pinned.value_or(0), group_index);

    // Remember the bound group so its views' accesses are declared at dispatch, the point work runs.
    // The forward async-upload wait for each bound buffer is folded in there too, via track_buffer_access.
    // The root-parameter indices come from the pipeline layout's slot, not the group.
    _bound_groups[group_index] = dg;
    if (gslot.resource_root_param >= 0)
        _list->SetComputeRootDescriptorTable(UINT(gslot.resource_root_param), dg->table_start);
    if (gslot.sampler_root_param >= 0)
        _list->SetComputeRootDescriptorTable(UINT(gslot.sampler_root_param), dg->sampler_table_start);
}

void dx12_command_list::compute_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset)
{
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a compute pipeline before setting inline constants");
    CC_ASSERT(_bound_pipeline_layout->inline_constants_root_param >= 0, "the bound pipeline layout declares no "
                                                                        "inline_constants block");
    CC_ASSERT(data.size() % 4 == 0, "inline-constants payload size must be a multiple of 4 bytes");

    isize const off = offset.value_or(0);
    CC_ASSERT(off >= 0 && off % 4 == 0, "inline-constants offset must be non-negative and a multiple of 4");
    if (offset.has_value())
        CC_ASSERT(off + data.size() <= isize(_bound_pipeline_layout->inline_constants_num_32bit) * 4,
                  "partial inline-constants update exceeds the declared block size");
    else
        CC_ASSERT(data.size() == isize(_bound_pipeline_layout->inline_constants_num_32bit) * 4,
                  "full inline-constants replace must match the declared block size");

    _list->SetComputeRoot32BitConstants(UINT(_bound_pipeline_layout->inline_constants_root_param),
                                        UINT(data.size() / 4), data.data(), UINT(off / 4));
}

void dx12_command_list::compute_dispatch(int x, int y, int z)
{
    CC_ASSERT(x >= 0 && y >= 0 && z >= 0, "dispatch group counts must be non-negative");
    CC_ASSERTF(x <= sg::max_dispatch_groups_per_dimension && y <= sg::max_dispatch_groups_per_dimension
                   && z <= sg::max_dispatch_groups_per_dimension,
               "dispatch of ({}, {}, {}) groups exceeds the {} per dimension every backend allows", x, y, z,
               sg::max_dispatch_groups_per_dimension);
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a compute pipeline before dispatch");

    // dx12 binds targets with OMSetRenderTargets rather than a real render pass, so this would likely work here —
    // but Vulkan rejects a dispatch inside a render-pass instance outright, and the barriers below would transition
    // a still-bound target, which is exactly what end_rendering unbinds to avoid.
    CC_ASSERT(!_in_render_pass, "dispatch must not be recorded inside a rendering scope; close the scope first");

    // Declare each bound group's shader accesses before the dispatch: the tracker emits any intra-list
    // hazard barrier (e.g. a prior copy_write → shader_read RAW, or a WAW between two dispatches).
    // Cross-list visibility rides on D3D12 decaying buffers to COMMON at ExecuteCommandLists.
    bind_software_trace(*_bound_pipeline_layout, _bound_groups, false);
    // the threads dispatch_threads asked for, which a pipeline dispatched by threads alone returns past
    if (_bound_pipeline_layout->dispatch_grid_root_param >= 0)
    {
        u32 const grid[4] = {u32(_dispatch_grid[0]), u32(_dispatch_grid[1]), u32(_dispatch_grid[2]), 0};
        _list->SetComputeRoot32BitConstants(UINT(_bound_pipeline_layout->dispatch_grid_root_param), 4, grid, 0);
    }
    declare_group_accesses(_bound_groups, _bound_footprint, sg::pipeline_stage_flag::compute);

    // Array bindings are not auto-tracked — apply (and account for) the caller's explicit declarations.
    declare_array_accesses(_bound_groups, _bound_footprint, _bound_footprint_owner, sg::pipeline_stage_flag::compute,
                           _compute_arrays);

    // Emit every hazard the bound resources declared, batched, right before the dispatch consumes them.
    flush_barriers();
    _list->Dispatch(UINT(x), UINT(y), UINT(z));
}

void dx12_command_list::compute_dispatch_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes)
{
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a compute pipeline before dispatch");
    CC_ASSERT(!_in_render_pass, "dispatch must not be recorded inside a rendering scope; close the scope first");
    auto const buffer = std::dynamic_pointer_cast<dx12_buffer const>(args);
    CC_ASSERT(buffer != nullptr, "indirect dispatch arguments are not a dx12 buffer");
    CC_ASSERT(!buffer->is_expired(), "indirect dispatch arguments are a transient buffer used past its epoch");

    // The arguments are read by the command processor, a stage of their own, before the dispatch runs at all.
    track_buffer_access(buffer, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    bind_software_trace(*_bound_pipeline_layout, _bound_groups, false);
    declare_group_accesses(_bound_groups, _bound_footprint, sg::pipeline_stage_flag::compute);
    declare_array_accesses(_bound_groups, _bound_footprint, _bound_footprint_owner, sg::pipeline_stage_flag::compute,
                           _compute_arrays);
    flush_barriers();

    _list->ExecuteIndirect(_ctx._dispatch_signature.Get(), 1, buffer->_resource.Get(), UINT64(offset_in_bytes), nullptr,
                           0);
}

void dx12_command_list::raytracing_bind_pipeline(sg::raytracing_pipeline const& pipeline)
{
    keep_bound(pipeline.weak_from_this().lock());
    auto const* rp = dynamic_cast<dx12_raytracing_pipeline const*>(&pipeline);
    CC_ASSERT(rp != nullptr, "raytracing_pipeline is not a dx12 raytracing_pipeline");

    // Query the DXR command-list interface OUTSIDE the assert — SetPipelineState1 lives on it, and the
    // As() out-param is a real side effect CC_ASSERT would compile out with asserts off.
    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    // Ray tracing binds through the compute root signature; set the shader-visible heaps first, then the
    // global root signature, then the state object (SetPipelineState1, not SetPipelineState).
    ID3D12DescriptorHeap* heaps[] = {_ctx._descriptor_heap.heap.Get(), _ctx._sampler_heap.heap.Get()};
    _list->SetDescriptorHeaps(2, heaps);
    _descriptor_heaps_set = true;
    _list->SetComputeRootSignature(rp->layout->root_signature.Get());
    list4->SetPipelineState1(rp->state_object.Get());
    bind_sampler_tables(*rp->layout, false);
    bind_debug_window(*rp->layout, pipeline.footprint(), false);

    _bound_pipeline_layout = rp->layout.get();
    _bound_groups.clear_resize_to_filled(_bound_pipeline_layout->groups.size(), nullptr);
    _bound_footprint = &pipeline.footprint();
    _bound_footprint_owner = &pipeline;
}

void dx12_command_list::raytracing_bind_group(int group_index, sg::binding_group const& group)
{
    keep_bound(group.weak_from_this().lock());
    // Identical to compute: DXR binds through the compute root signature.
    compute_bind_group(group_index, group);
}

void dx12_command_list::raytracing_dispatch_rays(sg::raytracing_shader_table const& table,
                                                 sg::raygen_index raygen,
                                                 int width,
                                                 int height,
                                                 int depth)
{
    CC_ASSERT(width >= 1 && height >= 1 && depth >= 1, "dispatch_rays dimensions must be >= 1");
    CC_ASSERT(i64(width) * i64(height) * i64(depth) <= (i64(1) << 30), "dispatch_rays exceeds the 2^30 "
                                                                       "total-thread limit");
    CC_ASSERT(_bound_pipeline_layout != nullptr, "bind a raytracing pipeline before dispatch_rays");

    // Same rule as compute_dispatch: Vulkan forbids tracing inside a render-pass instance, and the hazard declares
    // below would transition a target the output-merger still has bound.
    CC_ASSERT(!_in_render_pass, "dispatch_rays must not be recorded inside a rendering scope; close the scope first");

    auto const* dt = dynamic_cast<dx12_raytracing_shader_table const*>(&table);
    CC_ASSERT(dt != nullptr, "raytracing_shader_table is not a dx12 shader table");

    ComPtr<ID3D12GraphicsCommandList4> list4;
    [[maybe_unused]] HRESULT const list4_hr = _list.As(&list4);
    CC_ASSERT(SUCCEEDED(list4_hr) && list4, "ID3D12GraphicsCommandList4 unavailable (SDK/driver too old for DXR)");

    // Declare each bound group's accesses at the raytracing stage (a bound TLAS surfaces as accel_read), same
    // rhythm as compute_dispatch.
    bind_software_trace(*_bound_pipeline_layout, _bound_groups, false);
    declare_group_accesses(_bound_groups, _bound_footprint, sg::pipeline_stage_flag::raytracing);

    // Array bindings are not auto-tracked — apply (and account for) the caller's explicit declarations.
    declare_array_accesses(_bound_groups, _bound_footprint, _bound_footprint_owner, sg::pipeline_stage_flag::raytracing,
                           _compute_arrays);

    // The shader table buffer is read by the fixed-function ray dispatch.
    track_buffer_access(dt->buffer, sg::pipeline_stage_flag::raytracing, sg::access_flag::shader_read);

    flush_barriers();

    D3D12_DISPATCH_RAYS_DESC desc = {};
    desc.RayGenerationShaderRecord = dt->raygen_record(raygen);
    desc.MissShaderTable = dt->miss_table;
    desc.HitGroupTable = dt->hit_table;
    desc.CallableShaderTable = dt->callable_table;
    desc.Width = UINT(width);
    desc.Height = UINT(height);
    desc.Depth = UINT(depth);
    list4->DispatchRays(&desc);
}

u32 dx12_command_list::compute_declare_array_buffer_access(cc::string_view binding_name,
                                                           cc::span<sg::array_buffer_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_buffer_access requires a binding name");
    // Arrays / bindless are not auto-tracked: which elements a shader indexes, and how, cannot be inferred, so the caller declares it here.
    // In force for every dispatch and trace until withdrawn, met by whichever bound group holds the array at each.
    auto const id = next_array_declaration_id();
    _compute_arrays.declare_buffers(id, binding_name, elements);
    return id;
}

u32 dx12_command_list::compute_declare_array_texture_access(cc::string_view binding_name,
                                                            cc::span<sg::array_texture_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_texture_access requires a binding name");
    auto const id = next_array_declaration_id();
    _compute_arrays.declare_textures(id, binding_name, elements);
    return id;
}

void dx12_command_list::withdraw_array_declaration(u32 id)
{
    if (!_compute_arrays.withdraw(id))
        (void)_raster_arrays.withdraw(id);
}

void dx12_command_list::declare_debug_window(sg::impl::pipeline_footprint const* footprint,
                                             sg::pipeline_stage_flags op_stages)
{
    if (_bound_debug_window == nullptr)
        return;
    // every op declares it, so no list starts while the copy queue still resets the window, and appends never wait on each other
    auto const stages
        = footprint != nullptr && !footprint->debug_stages().is_empty() ? footprint->debug_stages() : op_stages;
    (void)track_buffer_access(_bound_debug_window, stages, sg::access_flag::shader_append);
}

void dx12_command_list::declare_group_accesses(cc::span<dx12_binding_group const* const> groups,
                                               sg::impl::pipeline_footprint const* footprint,
                                               sg::pipeline_stage_flags op_stages)
{
    declare_debug_window(footprint, op_stages);
    for (auto group = 0; group < int(groups.size()); ++group)
        if (groups[group] != nullptr)
            declare_group_views(group, *groups[group], footprint, op_stages);
}

void dx12_command_list::declare_group_views(int group_index,
                                            dx12_binding_group const& group,
                                            sg::impl::pipeline_footprint const* footprint,
                                            sg::pipeline_stage_flags op_stages)
{
    for (auto const& view : group.hazard_views)
        if (view.buffer)
            if (auto const a = sg::access_at(footprint, group_index, view.binding, view.bound_as, op_stages);
                a.has_value())
                track_buffer_access(view.buffer, a.value().stages, a.value().access);

    // A bound texture also moves to the layout its view class needs, a sampled one to shader_texture and a
    // storage one to shader_image, but only where the code touches it at all.
    for (auto const& tv : group.texture_hazard_views)
        if (auto const a = sg::access_at(footprint, group_index, tv.binding, tv.bound_as, op_stages); a.has_value())
            track_texture_access(tv.texture, tv.range, a.value().stages, a.value().access,
                                 sg::shader_layout_of(tv.bound_as));
}

void dx12_command_list::declare_array_accesses(cc::span<dx12_binding_group const* const> groups,
                                               sg::impl::pipeline_footprint const* footprint,
                                               void const* pipeline,
                                               sg::pipeline_stage_flags op_stages,
                                               sg::impl::array_declaration_book& book)
{
    // Which elements of an array a shader indexes cannot be inferred, so the caller declares them, for as long as it likes.
    // Every bound group holding an array meets the declarations naming it; a group is kept alive by keep_bound, so its
    // address is its identity for the whole list.
    _array_sites.clear();
    for (auto group = 0; group < int(groups.size()); ++group)
        if (groups[group] != nullptr)
            for (auto const& ab : groups[group]->array_bindings)
                _array_sites.push_back({.group = groups[group], .group_index = group, .array = &ab});
    if (_array_sites.empty())
        return;

    auto const skipped = book.apply(
        cc::span<sg::impl::array_site<dx12_array_binding> const>(_array_sites), footprint, pipeline, op_stages,
        _member_writes, _stats,
        [&](dx12_array_element const& element, sg::pipeline_stage_flags stages, sg::access_flags access)
        { return track_buffer_access(element.buffer, stages, access, true); },
        [&](dx12_array_element const& element, sg::pipeline_stage_flags stages, sg::access_flags access,
            sg::texture_layout layout)
        { return track_texture_access(element.texture, element.range, stages, access, layout, true); },
        [&](dx12_array_binding const& ab, dx12_array_element const& element, sg::impl::array_plan const& plan)
        {
            if (element.buffer != nullptr)
            {
                // One global barrier for the buffers rather than one per element.
                track_buffer_access(element.buffer, plan.stages, plan.cover_access);
                _global_barrier_buffers.insert(element.buffer.get());
            }
            else
            {
                // A global barrier moves no layout, so a texture still gets its own transition where it needs one.
                track_texture_access(element.texture, element.range, plan.stages, plan.cover_access,
                                     sg::shader_layout_of(ab.bound_as));
            }
        });
    _skip_guard.arm(skipped, _member_writes);
}

void dx12_command_list::upload_bytes_to_buffer(sg::raw_buffer_handle buffer,
                                               cc::span<byte const> data,
                                               isize offset_in_bytes)
{
    CC_ASSERT(buffer != nullptr, "upload target buffer is null");
    auto const dst = std::dynamic_pointer_cast<dx12_buffer const>(buffer);
    CC_ASSERT(dst != nullptr, "buffer is not a dx12 buffer");
    CC_ASSERT(!dst->is_expired(), "upload target is a transient buffer used past its epoch (expired)");
    CC_ASSERT(offset_in_bytes >= 0 && offset_in_bytes + data.size() <= dst->size_in_bytes(), "upload range is out of "
                                                                                             "the buffer's bounds");
    if (data.empty())
        return;
    CC_ASSERT(dst->usage().has(sg::buffer_usage::copy_dst), "upload target buffer must have "
                                                            "buffer_usage::copy_dst");
    // Order this write against any prior use of the buffer in this list (precise, no bounce through COMMON)
    // and fold in the forward async-upload wait, then record the copy.
    track_buffer_access(dst, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();
    _ctx._upload_inline.upload_buffer(*this, *dst, data, offset_in_bytes);
}

sg::bytes_future dx12_command_list::download_bytes_from_buffer(sg::raw_buffer_handle buffer,
                                                               isize offset_in_bytes,
                                                               isize size_in_bytes)
{
    CC_ASSERT(buffer != nullptr, "download source buffer is null");
    auto const src = std::dynamic_pointer_cast<dx12_buffer const>(buffer);
    CC_ASSERT(src != nullptr, "buffer is not a dx12 buffer");
    CC_ASSERT(!src->is_expired(), "download source is a transient buffer used past its epoch (expired)");
    CC_ASSERT(size_in_bytes >= 0, "download size must be non-negative");
    CC_ASSERT(offset_in_bytes >= 0 && offset_in_bytes + size_in_bytes <= src->size_in_bytes(),
              "download range is out of the buffer's bounds");
    if (size_in_bytes > 0)
    {
        CC_ASSERT(src->usage().has(sg::buffer_usage::copy_src), "download source buffer must have "
                                                                "buffer_usage::copy_src");
    }
    // Order this read against any prior write of the buffer in this list, and fold in the forward
    // async-upload wait, then record the readback copy.
    if (size_in_bytes > 0)
        track_buffer_access(src, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    flush_barriers();
    return _ctx._download_inline.download_buffer(*this, *src, offset_in_bytes, size_in_bytes);
}

void dx12_command_list::upload_bytes_to_texture(sg::raw_texture_handle texture,
                                                cc::span<byte const> pixels,
                                                sg::subresource_index const& subresource,
                                                sg::texture_region const& region)
{
    CC_ASSERT(texture != nullptr, "upload target texture is null");
    auto const dst = std::dynamic_pointer_cast<dx12_texture const>(texture);
    CC_ASSERT(dst != nullptr, "texture is not a dx12 texture");
    CC_ASSERT(!dst->is_expired(), "upload target is a transient texture used past its epoch (expired)");
    CC_ASSERT(dst->usage().has(sg::texture_usage::copy_dst), "upload target texture must have "
                                                             "texture_usage::copy_dst");

    // The region is already resolved (whole subresource / bounds-checked / empty→skipped) by the sg layer.
    dx12_texture_footprint const fp = compute_texture_footprint(dst->description(), subresource, region);
    CC_ASSERT(pixels.size() == fp.tight_size(), "pixel data size does not match the copy region");

    // Transition the target subresource to copy_dst (from whatever it was last used as), then record the copy.
    track_texture_access(dst, subresource, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write,
                         sg::texture_layout::copy_dst);
    flush_barriers();
    _ctx._upload_inline.upload_texture(*this, dst->_resource.Get(), fp, pixels);
}

sg::bytes_future dx12_command_list::download_bytes_from_texture(sg::raw_texture_handle texture,
                                                                sg::subresource_index const& subresource,
                                                                sg::texture_region const& region)
{
    CC_ASSERT(texture != nullptr, "download source texture is null");
    auto const src = std::dynamic_pointer_cast<dx12_texture const>(texture);
    CC_ASSERT(src != nullptr, "texture is not a dx12 texture");
    CC_ASSERT(!src->is_expired(), "download source is a transient texture used past its epoch (expired)");
    CC_ASSERT(src->usage().has(sg::texture_usage::copy_src), "download source texture must have "
                                                             "texture_usage::copy_src");

    // The region is already resolved (whole subresource / bounds-checked / empty→skipped) by the sg layer.
    dx12_texture_footprint const fp = compute_texture_footprint(src->description(), subresource, region);

    // Transition the source subresource to copy_src, then record the readback copy.
    track_texture_access(src, subresource, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read,
                         sg::texture_layout::copy_src);
    flush_barriers();
    return _ctx._download_inline.download_texture(*this, src->_resource.Get(), fp);
}

void dx12_command_list::copy_buffer_region(sg::raw_buffer_handle src,
                                           sg::raw_buffer_handle dst,
                                           isize src_offset_in_bytes,
                                           isize dst_offset_in_bytes,
                                           isize size_in_bytes)
{
    CC_ASSERT(src != nullptr, "copy source buffer is null");
    CC_ASSERT(dst != nullptr, "copy dest buffer is null");
    auto const s = std::dynamic_pointer_cast<dx12_buffer const>(src);
    auto const d = std::dynamic_pointer_cast<dx12_buffer const>(dst);
    CC_ASSERT(s != nullptr && d != nullptr, "buffer is not a dx12 buffer");
    CC_ASSERT(!s->is_expired() && !d->is_expired(), "copy uses a transient buffer past its epoch (expired)");
    CC_ASSERT(size_in_bytes >= 0, "copy size must be non-negative");
    CC_ASSERT(src_offset_in_bytes >= 0 && src_offset_in_bytes + size_in_bytes <= s->size_in_bytes(),
              "copy source range is out of the buffer's bounds");
    CC_ASSERT(dst_offset_in_bytes >= 0 && dst_offset_in_bytes + size_in_bytes <= d->size_in_bytes(),
              "copy dest range is out of the buffer's bounds");
    if (size_in_bytes == 0)
        return;
    CC_ASSERT(s->usage().has(sg::buffer_usage::copy_src), "copy source buffer must have "
                                                          "buffer_usage::copy_src");
    CC_ASSERT(d->usage().has(sg::buffer_usage::copy_dst), "copy dest buffer must have "
                                                          "buffer_usage::copy_dst");
    // Same-buffer copy: the source and destination ranges must not overlap.
    bool const same_resource = s->_resource.Get() == d->_resource.Get();
    if (same_resource)
        CC_ASSERT(dst_offset_in_bytes + size_in_bytes <= src_offset_in_bytes
                      || src_offset_in_bytes + size_in_bytes <= dst_offset_in_bytes,
                  "source and destination ranges overlap in a same-buffer copy");

    // Order the copy against prior use of each buffer.
    // A self-copy reads and writes one resource, so it is declared as a single combined access — one barrier; distinct buffers are ordered independently.
    if (same_resource)
        track_buffer_access(s, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read | sg::access_flag::copy_write);
    else
    {
        track_buffer_access(s, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
        track_buffer_access(d, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    }

    flush_barriers();
    _list->CopyBufferRegion(d->_resource.Get(), UINT64(dst_offset_in_bytes), s->_resource.Get(),
                            UINT64(src_offset_in_bytes), UINT64(size_in_bytes));
}

void dx12_command_list::copy_buffer_to_texture(sg::raw_buffer_handle src,
                                               isize src_offset_in_bytes,
                                               isize src_row_pitch_in_bytes,
                                               sg::raw_texture_handle dst,
                                               sg::subresource_index const& subresource,
                                               sg::texture_region const& region)
{
    auto const s = std::dynamic_pointer_cast<dx12_buffer const>(src);
    auto const d = std::dynamic_pointer_cast<dx12_texture const>(dst);
    CC_ASSERT(s != nullptr && d != nullptr, "copy resources are not dx12 resources");
    CC_ASSERT(!s->is_expired(), "copy source is a transient buffer used past its epoch (expired)");
    CC_ASSERT(!d->is_expired(), "copy target is a transient texture used past its epoch (expired)");

    dx12_texture_footprint const fp = compute_texture_footprint(d->description(), subresource, region);

    track_buffer_access(s, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    track_texture_access(d, subresource, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write,
                         sg::texture_layout::copy_dst);
    flush_barriers();

    D3D12_TEXTURE_COPY_LOCATION dst_loc = {};
    dst_loc.pResource = d->_resource.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = fp.subresource;

    D3D12_TEXTURE_COPY_LOCATION src_loc = {};
    src_loc.pResource = s->_resource.Get();
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint.Offset = UINT64(src_offset_in_bytes);
    src_loc.PlacedFootprint.Footprint.Format = fp.format;
    src_loc.PlacedFootprint.Footprint.Width = UINT(fp.width);
    src_loc.PlacedFootprint.Footprint.Height = UINT(fp.height);
    src_loc.PlacedFootprint.Footprint.Depth = UINT(fp.depth);
    src_loc.PlacedFootprint.Footprint.RowPitch = UINT(src_row_pitch_in_bytes);

    _list->CopyTextureRegion(&dst_loc, UINT(fp.x), UINT(fp.y), UINT(fp.z), &src_loc, nullptr);
}

void dx12_command_list::copy_texture_to_buffer(sg::raw_texture_handle src,
                                               sg::subresource_index const& subresource,
                                               sg::texture_region const& region,
                                               sg::raw_buffer_handle dst,
                                               isize dst_offset_in_bytes,
                                               isize dst_row_pitch_in_bytes)
{
    auto const s = std::dynamic_pointer_cast<dx12_texture const>(src);
    auto const d = std::dynamic_pointer_cast<dx12_buffer const>(dst);
    CC_ASSERT(s != nullptr && d != nullptr, "copy resources are not dx12 resources");
    CC_ASSERT(!s->is_expired(), "copy source is a transient texture used past its epoch (expired)");
    CC_ASSERT(!d->is_expired(), "copy target is a transient buffer used past its epoch (expired)");

    dx12_texture_footprint const fp = compute_texture_footprint(s->description(), subresource, region);

    track_texture_access(s, subresource, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read,
                         sg::texture_layout::copy_src);
    track_buffer_access(d, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    D3D12_TEXTURE_COPY_LOCATION src_loc = {};
    src_loc.pResource = s->_resource.Get();
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src_loc.SubresourceIndex = fp.subresource;

    D3D12_TEXTURE_COPY_LOCATION dst_loc = {};
    dst_loc.pResource = d->_resource.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst_loc.PlacedFootprint.Offset = UINT64(dst_offset_in_bytes);
    dst_loc.PlacedFootprint.Footprint.Format = fp.format;
    dst_loc.PlacedFootprint.Footprint.Width = UINT(fp.width);
    dst_loc.PlacedFootprint.Footprint.Height = UINT(fp.height);
    dst_loc.PlacedFootprint.Footprint.Depth = UINT(fp.depth);
    dst_loc.PlacedFootprint.Footprint.RowPitch = UINT(dst_row_pitch_in_bytes);

    auto const box = D3D12_BOX{.left = UINT(fp.x),
                               .top = UINT(fp.y),
                               .front = UINT(fp.z),
                               .right = UINT(fp.x + fp.width),
                               .bottom = UINT(fp.y + fp.height),
                               .back = UINT(fp.z + fp.depth)};
    _list->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, &box);
}

void dx12_command_list::copy_texture_to_texture(sg::raw_texture_handle src,
                                                sg::subresource_index const& src_subresource,
                                                sg::texture_region const& region,
                                                sg::raw_texture_handle dst,
                                                sg::subresource_index const& dst_subresource,
                                                tg::pos3i dst_offset)
{
    auto const s = std::dynamic_pointer_cast<dx12_texture const>(src);
    auto const d = std::dynamic_pointer_cast<dx12_texture const>(dst);
    CC_ASSERT(s != nullptr && d != nullptr, "copy resources are not dx12 resources");
    CC_ASSERT(!s->is_expired(), "copy source is a transient texture used past its epoch (expired)");
    CC_ASSERT(!d->is_expired(), "copy target is a transient texture used past its epoch (expired)");

    // The footprints give each side's subresource index and box in D3D12's terms: a 3D texture's z is a box coordinate, not a slice.
    auto const from = compute_texture_footprint(s->description(), src_subresource, region);
    auto const to = compute_texture_footprint(d->description(), dst_subresource,
                                              sg::texture_region{.offset = dst_offset, .size = region.size});

    track_texture_access(s, src_subresource, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read,
                         sg::texture_layout::copy_src);
    track_texture_access(d, dst_subresource, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write,
                         sg::texture_layout::copy_dst);
    flush_barriers();

    D3D12_TEXTURE_COPY_LOCATION src_loc = {};
    src_loc.pResource = s->_resource.Get();
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src_loc.SubresourceIndex = from.subresource;
    D3D12_TEXTURE_COPY_LOCATION dst_loc = {};
    dst_loc.pResource = d->_resource.Get();
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = to.subresource;
    auto const box = D3D12_BOX{.left = UINT(from.x),
                               .top = UINT(from.y),
                               .front = UINT(from.z),
                               .right = UINT(from.x + from.width),
                               .bottom = UINT(from.y + from.height),
                               .back = UINT(from.z + from.depth)};
    _list->CopyTextureRegion(&dst_loc, UINT(to.x), UINT(to.y), UINT(to.z), &src_loc, &box);
}

dx12_command_list::uav_clear_handles dx12_command_list::write_uav_clear_view(ID3D12Resource* resource,
                                                                             D3D12_UNORDERED_ACCESS_VIEW_DESC const& desc)
{
    if (_uav_clear_slot == cpu_descriptor_slot::invalid)
    {
        _uav_clear_slot = _ctx._uav_clear_heap->allocate();
        CC_ASSERT(_uav_clear_slot != cpu_descriptor_slot::invalid, "the UAV clear descriptor heap is exhausted");
    }
    auto const cpu = _ctx._uav_clear_heap->cpu_at(_uav_clear_slot);
    auto const shader_visible = _ctx._descriptor_heap.allocate_transient(1);
    _ctx._device->CreateUnorderedAccessView(resource, nullptr, &desc, cpu);
    _ctx._device->CreateUnorderedAccessView(resource, nullptr, &desc,
                                            _ctx._descriptor_heap.cpu_at(shader_visible.offset));
    if (!_descriptor_heaps_set)
    {
        ID3D12DescriptorHeap* heaps[] = {_ctx._descriptor_heap.heap.Get(), _ctx._sampler_heap.heap.Get()};
        _list->SetDescriptorHeaps(2, heaps);
        _descriptor_heaps_set = true;
    }
    return {.gpu = _ctx._descriptor_heap.gpu_at(shader_visible.offset), .cpu = cpu};
}

void dx12_command_list::copy_fill_buffer(sg::raw_buffer_handle const& dst,
                                         isize offset_in_bytes,
                                         isize size_in_bytes,
                                         u32 value)
{
    auto const d = std::dynamic_pointer_cast<dx12_buffer const>(dst);
    CC_ASSERT(d != nullptr, "buffer is not a dx12 buffer");
    if (!d->usage().has(sg::buffer_usage::readwrite_buffer))
    {
        sg::command_list::copy_fill_buffer(dst, offset_in_bytes, size_in_bytes, value);
        return;
    }

    // A typed R32_UINT view, whose clear writes the first value into every element.
    auto desc = D3D12_UNORDERED_ACCESS_VIEW_DESC{};
    desc.Format = DXGI_FORMAT_R32_UINT;
    desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    desc.Buffer.FirstElement = UINT64(offset_in_bytes / 4);
    desc.Buffer.NumElements = UINT(size_in_bytes / 4);

    track_buffer_access(d, sg::pipeline_stage_flag::clear, sg::access_flag::shader_write);
    flush_barriers();
    auto const handles = write_uav_clear_view(d->_resource.Get(), desc);
    UINT const values[4] = {value, value, value, value};
    _list->ClearUnorderedAccessViewUint(handles.gpu, handles.cpu, d->_resource.Get(), values, 0, nullptr);
}

void dx12_command_list::copy_clear_texture(sg::raw_texture_handle const& texture,
                                           sg::subresource_range const& range,
                                           sg::impl::texture_clear_value const& value)
{
    auto const t = std::dynamic_pointer_cast<dx12_texture const>(texture);
    CC_ASSERT(t != nullptr, "texture is not a dx12 texture");
    if (!t->usage().has(sg::texture_usage::image))
    {
        sg::command_list::copy_clear_texture(texture, range, value);
        return;
    }

    track_texture_access(t, range, sg::pipeline_stage_flag::clear, sg::access_flag::shader_write,
                         sg::texture_layout::shader_image);
    flush_barriers();

    auto const& description = t->description();
    auto const first_layer = UINT(range.array_range.start);
    auto const layers = UINT(range.array_range.end - range.array_range.start);
    for (auto mip = range.mip_range.start; mip < range.mip_range.end; ++mip)
    {
        // One view over every layer of the range at this mip; a 3D view spans all of the mip's depth.
        auto desc = D3D12_UNORDERED_ACCESS_VIEW_DESC{};
        desc.Format = to_dxgi_format(description.format);
        switch (description.dimension)
        {
        case sg::texture_dimension::d1:
            desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE1DARRAY;
            desc.Texture1DArray = {.MipSlice = UINT(mip), .FirstArraySlice = first_layer, .ArraySize = layers};
            break;
        case sg::texture_dimension::d2:
            desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
            desc.Texture2DArray
                = {.MipSlice = UINT(mip), .FirstArraySlice = first_layer, .ArraySize = layers, .PlaneSlice = 0};
            break;
        case sg::texture_dimension::d3:
            desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
            desc.Texture3D = {.MipSlice = UINT(mip), .FirstWSlice = 0, .WSize = UINT(-1)};
            break;
        }

        auto const handles = write_uav_clear_view(t->_resource.Get(), desc);
        if (value.is_integer)
            _list->ClearUnorderedAccessViewUint(handles.gpu, handles.cpu, t->_resource.Get(), value.words, 0, nullptr);
        else
        {
            FLOAT const floats[4] = {cc::bit_cast<f32>(value.words[0]), cc::bit_cast<f32>(value.words[1]),
                                     cc::bit_cast<f32>(value.words[2]), cc::bit_cast<f32>(value.words[3])};
            _list->ClearUnorderedAccessViewFloat(handles.gpu, handles.cpu, t->_resource.Get(), floats, 0, nullptr);
        }
    }
}

void dx12_command_list::debug_marker_begin(cc::string_view name, bool)
{
    // PIX's metadata 1 is WINPIX_EVENT_ANSI_VERSION: the payload is the terminated name itself.
    auto text = cc::string(name);
    _list->BeginEvent(1, text.c_str_materialize(), UINT(text.size() + 1));
}

void dx12_command_list::debug_marker_end(bool)
{
    _list->EndEvent();
}

void dx12_command_list::debug_marker_insert(cc::string_view name, bool)
{
    auto text = cc::string(name);
    _list->SetMarker(1, text.c_str_materialize(), UINT(text.size() + 1));
}

cc::result<std::unique_ptr<dx12_command_list>> dx12_context::create_dx12_command_list()
{
    // Single DIRECT queue for now; the pool is per-queue-ready for the copy/compute/video queues to come.
    auto constexpr queue = D3D12_COMMAND_LIST_TYPE_DIRECT;
    auto acquired = _cmd_pool.acquire_command_list(queue);
    CC_RETURN_IF_ERROR(acquired);

    _open_command_lists.fetch_add(1, std::memory_order_relaxed); // must reach 0 before the epoch can advance
    // Left open (recording); submit closes it.
    // Stamped with the epoch it must be submitted/dropped in, plus an access-tracking slot that keys its private per-resource state, released on submit/drop.
    // The slot allocator is internally synchronized, and creation touches no resource layout, so it needs no extra sync.
    // No pre-list here: it is created only if this list turns out to need entry barriers at submit.
    return std::make_unique<dx12_command_list>(*this, current_epoch(), _command_list_slots.acquire(), queue,
                                               cc::move(acquired.value().allocator.allocator),
                                               cc::move(acquired.value().list));
}

ID3D12GraphicsCommandList* dx12_context::acquire_pre_list(dx12_command_list& cmd)
{
    if (cmd._pre_list)
        return cmd._pre_list.Get();

    // Fallible, and reached from inside the submission lock.
    // Throwing rather than returning null: the caller records into whatever comes back, and a null there would drop
    // the entry barriers silently in a release build.
    // The unwind releases the submission guard, exactly as the Close failure below it does.
    auto acquired = _cmd_pool.acquire_command_list(cmd._queue);
    if (acquired.has_error())
        throw sg::allocation_exception("could not acquire a command list for a submit's entry barriers", 0,
                                       acquired.error());

    cmd._pre_allocator = cc::move(acquired.value().allocator.allocator);
    cmd._pre_list = cc::move(acquired.value().list);
    return cmd._pre_list.Get();
}

sg::submission_token dx12_context::submit_dx12_command_list(std::unique_ptr<dx12_command_list> cmd)
{
    // Barrier resolution plus ExecuteCommandLists — the per-submit CPU cost a frame pays whatever the GPU does.
    CC_RECORD_SCOPE("sg.command_list.submit");

    CC_ASSERT(cmd != nullptr, "cannot submit a null command list");
    sg::impl::end_array_declarations_at_submit(*cmd);
    CC_ASSERT(cmd->created_in_epoch() == current_epoch(), "a command list must be submitted in the epoch it was opened "
                                                          "in (it cannot span epochs)");

    // Finalize + Close + Execute + Signal all run under _next_submission, so for each list they are one atomic step in a single global order.
    // finalize writes each touched resource's current layout and the ExecuteCommandLists below realizes it, so finalize order must equal execute order.
    // Running both under this one lock is what guarantees that, since submit is thread-safe / multi_threaded, and it is what lets a resource's current state mean "after everything submitted so far".
    // Work that neither changes a layout nor needs the ordering (the reverse upload/download stamp, pool returns, slot release) runs after the lock.
    // The transfer waits, folded at submit rather than while recording: an upload or a readback enqueued after an
    // access was recorded, and before this submit, is still waited on.
    // That order is the calling thread's: a transfer another thread enqueues while this runs is the caller's hazard,
    // as it is on every backend, so nothing here needs _next_submission and the fold stays out of it.
    // The query resolve below tracks one more buffer, a transient one no transfer can name, so it owes no wait.
    cmd->fold_transfer_waits();

    sg::submission_token const token = _next_submission.lock(
        [&](sg::submission_token& next) -> sg::submission_token
        {
            // Resolve + read back this list's GPU queries first: it records commands (ResolveQueryData + the readback copy) that must land before Close.
            // It also touches a transient resolve buffer whose slot the finalize loop below then commits.
            // Its readbacks ride _pending_downloads and are stamped by enqueue_submitted at the end of this lambda.
            cmd->finalize_queries_before_close();

            // Finalize access tracking: each touched resource's layouts become the current ones, and what it returns
            // is what this list needs on ENTRY, resolved against the state the resource is really in by now.
            // Those go into the pre-list, executed ahead of this one, rather than into the list's own body — a list
            // that recorded second may submit first, so a barrier it recorded against a guess would name the wrong
            // LayoutBefore.
            // For buffers this is a no-op: a D3D12 buffer has no layout and decays to COMMON at ExecuteCommandLists.
            for (auto const& b : cmd->_touched_buffers)
                b->finalize_slot(cmd->slot());
            // Both sets stay populated for the reverse async-copy stamp below, which needs the submission token; cleared there.
            cc::vector<D3D12_TEXTURE_BARRIER> entry_barriers;
            for (auto const& t : cmd->_touched_textures)
                for (auto const& sb : t->finalize_slot(cmd->slot()))
                    entry_barriers.push_back(make_texture_barrier(t->_resource.Get(), sb.range, sb.barrier));

            CC_ASSERT(cmd->_pending_texture_barriers.empty() && cmd->_pending_buffer_barriers.empty(),
                      "a declared access was never flushed by a GPU op");

            if (!entry_barriers.empty())
            {
                count_barriers(_stats, {}, entry_barriers);
                submit_barriers(acquire_pre_list(*cmd), {}, entry_barriers);
            }
            if (cmd->_pre_list)
            {
                HRESULT const pre_closed = cmd->_pre_list->Close();
                CC_ASSERT(SUCCEEDED(pre_closed), "ID3D12GraphicsCommandList::Close failed (entry barriers)");
            }

            HRESULT const hr = cmd->_list->Close();
            if (FAILED(hr))
            {
                // A lost device surfaces here as a removed HRESULT — throw so the caller tears down and rebuilds, since submit is a device-timeline checkpoint.
                // Any other Close failure is an internal bug.
                // Throwing unwinds this lambda and releases _next_submission via its guard.
                if (note_device_removed_if_lost(hr, "command list Close"))
                    throw sg::device_lost_exception(device_loss_reason());
                CC_ASSERT(false, "ID3D12GraphicsCommandList::Close failed");
            }

            // If this list reads a resource an async upload is still writing, make the direct queue wait on that
            // resource's upload timeline before executing, so the copy is visible.
            // One Wait per timeline: over-waiting on a higher value is safe.
            for (auto const& w : cmd->_required_copy_waits)
            {
                sg::impl::before_forward_wait(w.group->forward_waits, w.value);
                _queue->Wait(w.group->fence.Get(), w.value);
            }

            // Symmetric reverse sync: if this list WRITES a resource an async readback is still reading, wait on that
            // resource's download timeline first.
            // The write then never overwrites bytes the read consumes.
            for (auto const& w : cmd->_required_download_waits)
            {
                sg::impl::before_forward_wait(w.group->forward_waits, w.value);
                _queue->Wait(w.group->fence.Get(), w.value);
            }

            // The pre-list first, so its entry transitions have run before anything the list itself recorded.
            //
            // Executed iff one was ever acquired, which is the condition rather than whether `entry_barriers` above
            // is empty: that vector says what THIS function put there, and anything else that recorded into the
            // pre-list — a test driving the declare/emit path by hand, say — would be dropped by that test.
            ID3D12CommandList* lists[2] = {cmd->_pre_list.Get(), cmd->_list.Get()};
            if (cmd->_pre_list)
                _queue->ExecuteCommandLists(2, lists);
            else
                _queue->ExecuteCommandLists(1, &lists[1]);

            // Take a monotonic completion token and signal it under this same lock, so token order equals queue submission and signal order.
            // The queue is free-threaded, but out-of-order signals would move the fence's completed value backwards and break is_submission_complete.
            sg::submission_token const t = next;
            next = sg::submission_token(u64(next) + 1);
            HRESULT const sig = _queue->Signal(_submission_fence.Get(), u64(t));
            _last_submitted_token.store(u64(t), std::memory_order_release);

            // Under this lock and past ExecuteCommandLists, so a list that finds a resource frozen is recorded after
            // this one is in the queue's order, and every write the freeze closes runs before it.
            sg::impl::complete_freezes_at_submit(*cmd);
            // Record device loss here but don't throw inside the lock; the throw happens after it releases.
            if (FAILED(sig) && !note_device_removed_if_lost(sig, "queue Signal"))
                CC_ASSERT(false, "ID3D12CommandQueue::Signal failed");

            // Stamp this list's deferred downloads with the token and hand them to the actor under the same lock, so the actor's copy order matches submission — and thus ring-allocation — order.
            _download_inline.enqueue_submitted(t, cmd->_pending_downloads);

            _stats.fold(sg::impl::recorded_stats(*cmd));
            _stats.add(sg::stat::command_lists_submitted);
            _stats.add(sg::stat::queue_waits, cmd->_required_copy_waits.size() + cmd->_required_download_waits.size());
            return t;
        });

    // Stamp every resource this list touched with the token, so a later async upload to it defers its copy behind this list — the reverse per-resource cross-queue sync.
    // Reuses the access tracker's touched sets.
    // Done after submit returns the token: the caller then issues the async upload, which reads this stamp, so the ordering holds.
    auto const stamp_token = [token](std::atomic<u64>& stamp)
    {
        u64 prev = stamp.load(std::memory_order_relaxed);
        while (prev < u64(token)
               && !stamp.compare_exchange_weak(prev, u64(token), std::memory_order_release, std::memory_order_relaxed))
        {
            // CAS retries; `prev` is refreshed with the current value each time.
        }
    };
    for (auto const& buf : cmd->_touched_buffers)
        stamp_token(buf->_last_used_submission_token);
    for (auto const& tex : cmd->_touched_textures)
        stamp_token(tex->_last_used_submission_token);
    cmd->_touched_buffers.clear();
    cmd->_touched_textures.clear();
    cmd->_written_buffers.clear();

    // The allocator is in flight until this epoch retires, so hand it to the pool's epoch capture.
    // The list is already closed and can be reused now — resetting an in-flight list onto a fresh, GPU-safe allocator is legal — so return it to the pool for the next acquire.
    _cmd_pool.return_command_list(cmd->_queue, cc::move(cmd->_list));
    _cmd_pool.return_submitted_allocator({cc::move(cmd->_allocator), cmd->_queue});
    if (cmd->_pre_list)
    {
        _cmd_pool.return_command_list(cmd->_queue, cc::move(cmd->_pre_list));
        _cmd_pool.return_submitted_allocator({cc::move(cmd->_pre_allocator), cmd->_queue});
    }
    _command_list_slots.release(cmd->slot());
    _open_command_lists.fetch_sub(1, std::memory_order_relaxed);
    cmd->_consumed = true; // its dtor must not auto-drop it

    // The Signal above may have observed device removal, marked rather than thrown inside the lock.
    // Surfaced only after the bookkeeping: this list was executed, and throwing over it would let its destructor
    // auto-drop it, an assert inside an unwind, which terminates instead of reporting the loss.
    if (is_device_lost())
        throw sg::device_lost_exception(device_loss_reason());
    return token;
}

void dx12_context::drop_dx12_command_list(std::unique_ptr<dx12_command_list> cmd)
{
    CC_ASSERT(cmd != nullptr, "cannot drop a null command list");
    CC_ASSERT(cmd->created_in_epoch() == current_epoch(), "a command list must be dropped in the epoch it was opened "
                                                          "in");
    reclaim_unsubmitted_command_list(*cmd);
}

void dx12_context::reclaim_unsubmitted_command_list(dx12_command_list& cmd)
{
    CC_ASSERT(!cmd._consumed, "command list already submitted or dropped");
    cmd._consumed = true;

    // Never submitted, so its recorded downloads will never run — reclaim their reserved readback space.
    _download_inline.discard_unsubmitted(cmd._pending_downloads);

    // Return any leased query heaps to the pool unresolved.
    // Handles handed out for this list keep an invalid shared future, so they stay valid-but-never-ready, like a cancelled download.
    for (auto& lease : cmd._leased_query_heaps)
        _query_system.release_heap(cc::move(lease));
    cmd._leased_query_heaps.clear();
    cmd._active_timestamp_lease = -1;

    // The recorded work never runs, so its declared accesses leave nothing behind.
    // Clear each touched resource's slot, which only decrements that resource's active-slot count: the current layout is unchanged and no barriers are emitted.
    // Then release the access-tracking slot.
    // No submit lock: drop changes no layout, and each resource's active-slot count and the slot allocator are already independently synced.
    for (auto const& b : cmd._touched_buffers)
        b->discard_slot(cmd.slot());
    for (auto const& t : cmd._touched_textures)
        t->discard_slot(cmd.slot());
    _command_list_slots.release(cmd.slot());
    cmd._touched_buffers.clear();
    cmd._touched_textures.clear();
    cmd._written_buffers.clear();

    // Never submitted, so the GPU never touched this allocator.
    // Close the list so it is poolable, then return both to the pool: the list for reuse, the allocator straight to the free pool.
    // It was never executed, so no epoch gates it; reset happens at reuse.
    // A removed device fails the Close, and this runs from a destructor too, where an assert would terminate.
    HRESULT const closed = cmd._list->Close();
    if (FAILED(closed) && !note_device_removed_if_lost(closed, "command list Close"))
        CC_ASSERT(false, "ID3D12GraphicsCommandList::Close failed");
    _cmd_pool.return_command_list(cmd._queue, cc::move(cmd._list));
    _cmd_pool.return_free_allocator({cc::move(cmd._allocator), cmd._queue});
    if (cmd._pre_list)
    {
        HRESULT const pre_closed = cmd._pre_list->Close();
        if (FAILED(pre_closed) && !note_device_removed_if_lost(pre_closed, "command list Close (entry barriers)"))
            CC_ASSERT(false, "ID3D12GraphicsCommandList::Close failed (entry barriers)");
        _cmd_pool.return_command_list(cmd._queue, cc::move(cmd._pre_list));
        _cmd_pool.return_free_allocator({cc::move(cmd._pre_allocator), cmd._queue});
    }
    _open_command_lists.fetch_sub(1, std::memory_order_relaxed);
}

dx12_command_list::~dx12_command_list()
{
    // Freed straight away rather than when the epoch retires: the recorded commands read none of these slots.
    for (auto const slot : _rtv_slots)
        _ctx.free_dx12_render_target_view(slot);
    if (_dsv_slot != cpu_descriptor_slot::invalid)
        _ctx.free_dx12_depth_stencil_view(_dsv_slot);
    if (_uav_clear_slot != cpu_descriptor_slot::invalid)
        _ctx.free_dx12_uav_clear_view(_uav_clear_slot);

    if (_consumed)
        return; // submitted or dropped explicitly — nothing to reclaim

    // Safety net: a list left neither submitted nor dropped.
    // Reclaim it like a drop so the open-list count, its slot, and its allocator/list don't leak — but warn, since the explicit call is required.
    CC_LOG_WARNING("command list destroyed without submit or drop — auto-dropping. Submit or drop every "
                   "command list explicitly through the context.");
    _ctx.reclaim_unsubmitted_command_list(*this);
}
} // namespace sg::backend::dx12

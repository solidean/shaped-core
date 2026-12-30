#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/record/stat.hh>
#include <shaped-graphics/binding/binding_group_layout.hh>
#include <shaped-graphics/binding/impl/portability.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/context/transient.hh>
#include <shaped-graphics/exceptions.hh>
#include <shaped-graphics/memory/allocation_info.hh>
#include <shaped-graphics/memory/memory_heap.hh>
#include <shaped-graphics/resource/pixel_format.hh>
#include <shaped-graphics/resource/raw_texture.hh>

namespace sg
{
void context_transient_scope::set_budget(isize size_in_bytes)
{
    CC_ASSERT(size_in_bytes > 0, "transient budget must be positive");
    // Record the request; it is applied at the next advance_epoch (see apply_pending_budget_at_epoch_boundary).
    _bump.lock([&](bump_state& s) { s.pending_budget = size_in_bytes; });
}

void context_transient_scope::set_texture_budget(isize size_in_bytes)
{
    CC_ASSERT(size_in_bytes > 0, "transient texture budget must be positive");
    _texture_bump.lock([&](bump_state& s) { s.pending_budget = size_in_bytes; });
}

void context_transient_scope::apply_pending_budget_at_epoch_boundary()
{
    // Never waits: the heap is only dropped here, and the next allocation creates one at the new budget.
    // Every transient resource placed in the old heap holds a handle to it, and its release is epoch-deferred.
    // So the old heap lives exactly as long as the GPU work that still reads it.
    auto const apply = [](bump_state& s)
    {
        if (s.pending_budget == 0)
            return;
        s.heap = nullptr;
        s.budget = s.pending_budget;
        s.head = 0;
        s.pending_budget = 0;
    };
    _bump.lock(apply);
    _texture_bump.lock(apply);
}

cc::result<isize> context_transient_scope::reserve(bump_state& s,
                                                   memory_heap_contents contents,
                                                   cc::function_ref<memory_requirements(memory_heap const&)> requirements_of)
{
    if (s.refused)
        return isize(-1);
    if (!s.heap) // lazily create the backing heap on first use
    {
        auto heap = _ctx.try_create_memory_heap(s.budget, contents);
        if (heap.has_error())
        {
            // Buffers have no other home, but a backend that places no textures still creates them dedicated.
            if (contents == memory_heap_contents::buffers)
                return cc::error(cc::move(heap.error()));
            s.refused = true;
            return isize(-1);
        }
        s.heap = heap.value();
        _ctx.keep_resident_longest(*s.heap);
        s.budget = s.heap->size_in_bytes();
    }

    u64 const epoch_now = u64(_ctx.current_epoch());
    if (epoch_now != s.last_epoch) // new epoch: reset the head (aliases prior epochs' storage)
    {
        s.head = 0;
        s.last_epoch = epoch_now;
    }

    // The head sits wherever the previous allocation ended, which a resource with a stricter alignment may not accept.
    // So each allocation starts at the head rounded up to its own alignment, never at the head itself.
    memory_requirements const reqs = requirements_of(*s.heap);
    if (!reqs.placeable)
        return isize(-1);
    auto const offset = cc::int_round_up_to_multiple(s.head, reqs.alignment_in_bytes);
    if (offset + reqs.size_in_bytes > s.budget)
    {
        // over budget: dedicated fallback, which a caller sizing its budget by what its epochs take reads back
        _ctx._stats.add(contents == memory_heap_contents::buffers ? stat::transient_buffer_overflow_bytes
                                                                  : stat::transient_texture_overflow_bytes,
                        reqs.size_in_bytes);
        return isize(-1);
    }
    s.head = offset + reqs.size_in_bytes;
    return offset;
}

raw_buffer_handle context_transient_scope::create_raw_buffer(isize size_in_bytes, buffer_usages usage)
{
    auto r = try_create_raw_buffer(size_in_bytes, usage);
    if (r.has_value())
        return cc::move(r.value());
    if (_ctx.is_device_lost())
        throw device_lost_exception(_ctx.device_loss_reason());
    throw allocation_exception("transient buffer allocation failed", size_in_bytes, r.error());
}

raw_buffer_handle context_transient_scope::create_raw_buffer_from_bytes(command_list& cmd,
                                                                        cc::span<byte const> bytes,
                                                                        buffer_usages usage)
{
    auto buffer = create_raw_buffer(bytes.size(), usage | buffer_usage::copy_dst);
    cmd.upload.bytes_to_buffer(buffer, bytes);
    return buffer;
}

cc::result<raw_buffer_handle> context_transient_scope::try_create_raw_buffer(isize size_in_bytes, buffer_usages usage)
{
    CC_ASSERT(size_in_bytes >= 0, "buffer size must be non-negative");

    allocation_info alloc;
    alloc.scope = lifetime_scope::transient;

    // Empty buffers own no storage; a dedicated transient allocation is enough.
    // Non-empty ones reserve a window from the per-epoch bump allocator, resetting the head when the epoch changes.
    if (size_in_bytes > 0)
    {
        auto reserved = _bump.lock(
            [&](bump_state& s) -> cc::result<allocation_info>
            {
                auto offset = reserve(s, memory_heap_contents::buffers, [&](memory_heap const& heap)
                                      { return heap.memory_requirements_for_buffer(size_in_bytes, usage); });
                CC_RETURN_IF_ERROR(offset);
                if (offset.value() < 0)
                {
                    CC_RECORD_ACCUM("sg.transient.committed", cc::rec::unit_count, 1);
                    return allocation_info{.scope = lifetime_scope::transient}; // over budget: committed fallback
                }
                allocation_info a = s.heap->acquire_allocation_for_buffer(size_in_bytes, usage, offset.value());
                a.scope = lifetime_scope::transient;
                return a;
            });
        CC_RETURN_IF_ERROR(reserved);
        alloc = reserved.value();
    }

    _ctx._stats.add(stat::buffers_created);
    auto created = _ctx.try_create_raw_buffer(size_in_bytes, usage, alloc);
    if (created.has_value())
        created.value()->_scope = lifetime_scope::transient;
    return created;
}

raw_texture_handle context_transient_scope::create_raw_texture(texture_description const& desc)
{
    auto r = try_create_raw_texture(desc);
    if (r.has_value())
        return cc::move(r.value());
    if (_ctx.is_device_lost())
        throw device_lost_exception(_ctx.device_loss_reason());
    throw allocation_exception("transient texture allocation failed", 0, r.error());
}

cc::result<raw_texture_handle> context_transient_scope::try_create_raw_texture(texture_description const& desc)
{
    if (auto unsupported = impl::find_unsupported_texture(_ctx.supports(feature::extended_image_formats), desc);
        unsupported.has_value())
        return cc::error(cc::move(unsupported.value()));
    if (is_compressed_format(desc.format) && !_ctx.supports(feature::texture_compression_bc))
        return cc::error("a block-compressed texture needs sg::feature::texture_compression_bc, which this device "
                         "lacks");
    if (auto error = desc.unaligned_block_error(_ctx.supports(feature::unaligned_block_compression)); !error.empty())
        return cc::error(cc::move(error));
    // Placed in this epoch's window of the textures heap where it fits, and dedicated where it does not.
    // Either way the backend expires it at the next epoch.
    auto const alloc = _texture_bump.lock(
        [&](bump_state& s)
        {
            auto const offset = reserve(s, memory_heap_contents::textures, [&](memory_heap const& heap)
                                        { return heap.memory_requirements_for_texture(desc); });
            if (!offset.has_value() || offset.value() < 0)
            {
                CC_RECORD_ACCUM("sg.transient.committed", cc::rec::unit_count, 1);
                return allocation_info{.scope = lifetime_scope::transient};
            }
            allocation_info a = s.heap->acquire_allocation_for_texture(desc, offset.value());
            a.scope = lifetime_scope::transient;
            return a;
        });
    _ctx._stats.add(stat::textures_created);
    auto created = _ctx.try_create_raw_texture(desc, alloc);
    if (created.has_value())
        created.value()->_scope = lifetime_scope::transient;
    return created;
}

binding_group_handle context_transient_scope::create_binding_group(binding_group_layout_handle layout,
                                                                   cc::span<named_view const> views,
                                                                   cc::span<named_sampler const> samplers)
{
    auto r = try_create_binding_group(cc::move(layout), views, samplers);
    if (r.has_value())
        return cc::move(r.value());
    if (_ctx.is_device_lost())
        throw device_lost_exception(_ctx.device_loss_reason());
    throw binding_group_exception(r.error());
}

cc::result<binding_group_handle> context_transient_scope::try_create_binding_group(binding_group_layout_handle layout,
                                                                                   cc::span<named_view const> views,
                                                                                   cc::span<named_sampler const> samplers)
{
    CC_ASSERT(layout != nullptr, "binding_group requires a binding_group_layout");
    if (auto unsupported = impl::find_unsupported_view(_ctx.supported_features(), layout->bindings(), views);
        unsupported.has_value())
        return cc::error(cc::move(unsupported.value()));
    if (auto null = impl::find_writable_null(layout->bindings(), views); null.has_value())
        return cc::error(cc::move(null.value()));
    _ctx._stats.add(stat::binding_groups_created);
    auto const checked = _ctx.portability_checks();
    auto const traced = _ctx.hit_record_checks();
    auto group = _ctx.try_create_binding_group(cc::move(layout), views, samplers, lifetime_scope::transient);
    if (group.has_value() && checked)
        impl::record_buffer_uses(*group.value(), views);
    if (group.has_value() && traced)
        impl::record_tlases(*group.value(), views);
    return group;
}

binding_group_handle context_transient_scope::create_binding_group(binding_group_layout_handle layout,
                                                                   cc::span<slotted_view const> views,
                                                                   cc::span<named_sampler const> samplers)
{
    auto r = try_create_binding_group(cc::move(layout), views, samplers);
    if (r.has_value())
        return cc::move(r.value());
    if (_ctx.is_device_lost())
        throw device_lost_exception(_ctx.device_loss_reason());
    throw binding_group_exception(r.error());
}

cc::result<binding_group_handle> context_transient_scope::try_create_binding_group(binding_group_layout_handle layout,
                                                                                   cc::span<slotted_view const> views,
                                                                                   cc::span<named_sampler const> samplers)
{
    CC_ASSERT(layout != nullptr, "binding_group requires a binding_group_layout");
    if (auto unsupported = impl::find_unsupported_view(_ctx.supported_features(), layout->bindings(), views);
        unsupported.has_value())
        return cc::error(cc::move(unsupported.value()));
    if (auto null = impl::find_writable_null(layout->bindings(), views); null.has_value())
        return cc::error(cc::move(null.value()));
    _ctx._stats.add(stat::binding_groups_created);
    // Only a slot needs the layout to name its binding, and only where the checks are on.
    auto const checked = _ctx.portability_checks() ? layout : binding_group_layout_handle();
    auto const traced = _ctx.hit_record_checks();
    auto group = _ctx.try_create_binding_group(cc::move(layout), views, samplers, lifetime_scope::transient);
    if (group.has_value() && checked != nullptr)
        impl::record_buffer_uses(*group.value(), *checked, views);
    if (group.has_value() && traced)
        impl::record_tlases(*group.value(), views);
    return group;
}
} // namespace sg

namespace sg
{
void context_transient_scope::release_heap_at_shutdown()
{
    // Nothing is drained here: shutdown has already waited the device idle, and a backend that has not is broken in
    // ways this cannot fix.
    auto const release = [](bump_state& s)
    {
        s.heap = nullptr;
        s.head = 0;
        s.last_epoch = 0;
    };
    _bump.lock(release);
    _texture_bump.lock(release);
}
} // namespace sg

sg::raw_view sg::context_transient_scope::implicit_constants(command_list& cmd, cc::vector<byte> block)
{
    // A constants block is read in rows of 16 bytes, and a buffer holding one is sized in 256-byte units on dx12.
    auto const view_size = cc::align_up(block.size(), isize(16));
    auto const raw = create_raw_buffer(cc::align_up(view_size, constants_buffer_offset_alignment),
                                       buffer_usage::constants_buffer | buffer_usage::copy_dst);
    cmd.upload.bytes_to_buffer(raw, block);
    return raw_buffer_view{.bound_as = view_class::constants,
                           .shape = view_shape::constants_block,
                           .buffer = raw,
                           .offset_in_bytes = 0,
                           .size_in_bytes = view_size};
}

#include "metal_command_list.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/assertf.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/math/bit.hh>
#include <clean-core/record/log.hh>
#include <shaped-graphics/backends/metal/metal_acceleration_structure.hh>
#include <shaped-graphics/backends/metal/metal_binding_group.hh>
#include <shaped-graphics/backends/metal/metal_buffer.hh>
#include <shaped-graphics/backends/metal/metal_compute_pipeline.hh>
#include <shaped-graphics/backends/metal/metal_context.hh>
#include <shaped-graphics/backends/metal/metal_format.hh>
#include <shaped-graphics/backends/metal/metal_raster_pipeline.hh>
#include <shaped-graphics/backends/metal/metal_raster_state.hh>
#include <shaped-graphics/backends/metal/metal_raytracing_pipeline.hh>
#include <shaped-graphics/backends/metal/metal_raytracing_shader_table.hh>
#include <shaped-graphics/backends/metal/metal_staging_ring.hh>
#include <shaped-graphics/backends/metal/metal_texture.hh>
#include <shaped-graphics/barrier/access_inference.hh> // shader_access_of
#include <shaped-graphics/binding/reserved_bindings.hh>
#include <shaped-graphics/context/impl/debug_windows.hh>
#include <shaped-graphics/exceptions.hh> // sg::exception, thrown where a recording seam has no error channel

namespace sg::backend::metal
{
namespace
{
/// Every stage of a render pipeline, the object and mesh stages included: a stage left out reads no binding at all.
constexpr auto all_render_stages
    = MTL::RenderStageVertex | MTL::RenderStageFragment | MTL::RenderStageObject | MTL::RenderStageMesh;

[[nodiscard]] MTL::LoadAction load_action_of(sg::target_op op)
{
    switch (op)
    {
    case sg::target_op::preserve:
        return MTL::LoadActionLoad;
    case sg::target_op::clear:
        return MTL::LoadActionClear;
    case sg::target_op::discard:
        return MTL::LoadActionDontCare;
    }
    return MTL::LoadActionLoad;
}


/// `rect` clamped to a target of `size`.
/// Metal's validation refuses a scissor reaching past the target, where dx12 and vulkan clip it, and sg allows one.
[[nodiscard]] MTL::ScissorRect scissor_within(tg::aabb2i const& rect, tg::vec2i size)
{
    auto const x0 = cc::clamp(rect.min[0], 0, size[0]);
    auto const y0 = cc::clamp(rect.min[1], 0, size[1]);
    auto const x1 = cc::clamp(rect.max[0], x0, size[0]);
    auto const y1 = cc::clamp(rect.max[1], y0, size[1]);
    return MTL::ScissorRect{NS::UInteger(x0), NS::UInteger(y0), NS::UInteger(x1 - x0), NS::UInteger(y1 - y0)};
}
} // namespace

metal_command_list::metal_command_list(metal_context& ctx,
                                       sg::epoch created_in,
                                       MTL4::CommandAllocator* allocator,
                                       MTL4::CommandBuffer* buffer)
  : sg::command_list(ctx, created_in), _metal_context(ctx), _allocator(allocator), _buffer(buffer)
{
    CC_ASSERT(_allocator != nullptr && _buffer != nullptr, "a metal command list needs both an allocator and a buffer");
    _buffer->beginCommandBuffer(_allocator);
    _slot = ctx.slots().acquire();
}

metal_command_list::~metal_command_list()
{
    // Ownership normally leaves through release_ownership at submit or drop.
    // A list destroyed still holding it was never handed to the context, so nothing else will free these — release them
    // here rather than leak, and say so, the way the vulkan backend does.
    if (_buffer == nullptr && _allocator == nullptr)
        return; // submitted or dropped: the context took the buffer, the allocator and the argument table

    CC_LOG_WARNING("command list destroyed without submit or drop — releasing it. Submit or drop every list you open.");

    end_recording(false);

    // The same unwind drop does, and for the same reason: a slot handed back still carrying this list's state makes
    // the next list on it skip every finalize, and a download nothing will ever run has to be cancelled rather than
    // left waiting.
    abandon_recording();

    if (_argument_table != nullptr)
        _argument_table->release();
    if (_buffer != nullptr)
        _buffer->release();
    if (_allocator != nullptr)
        _allocator->release();

    // The slot too, which submit and drop release and this path used to leak.
    // A leaked slot is permanent: the allocator hands out a bounded set, so enough of them exhaust the pool, and every
    // later advance_epoch sees a list that is not there.
    _metal_context.slots().release(_slot);
}

MTL4::ComputeCommandEncoder* metal_command_list::compute_encoder()
{
    if (_encoder != nullptr)
        return _encoder;
    CC_ASSERT(!_native_scope_open, "sg recorded onto a list while a native scope is open; let the scope go first");

    // Retained for the same reason the render encoder is: an autoreleased object outlives this call only by whichever
    // pool happens to be current, and a submit opens one of its own.
    _encoder = _buffer->computeCommandEncoder()->retain();

    // Every encoder opens by waiting on everything already committed to this queue, and closes by publishing its own
    // work — the two halves of MTL4's queue barrier pair, emitted unconditionally.
    //
    // **What orders two command buffers is the submission timeline, not this pair.**
    // A queue wait between the two commits leaves this barrier with no earlier work to find, and a pending async
    // transfer puts one there — see the wait in metal_context::submit_command_list, which is what the ordering
    // actually rests on, and tests/barrier/cross-list-ordering-test.cc, which fails without it.
    // The pair stays for the visibility half, so a write published by one encoder is readable by the next.
    _encoder->barrierAfterQueueStages(k_compute_encoder_stages, k_compute_encoder_stages, MTL4::VisibilityOptionDevice);
    if (_wait_for_native_fence)
    {
        _encoder->waitForFence(_metal_context.native_scope_fence(), k_compute_encoder_stages);
        _wait_for_native_fence = false;
    }

    // An encoder starts with no state, while sg's bound pipeline outlives it: a timestamp, a copy or a pass closes
    // the encoder between two dispatches that never rebind.
    if (_bound_compute != nullptr)
    {
        _encoder->setComputePipelineState(_bound_compute->state());
        _encoder->setArgumentTable(argument_table());
    }
    return _encoder;
}

MTL4::ArgumentTable* metal_command_list::argument_table()
{
    if (_argument_table != nullptr)
        return _argument_table;

    auto* const descriptor = MTL4::ArgumentTableDescriptor::alloc()->init();
    // One buffer slot per binding group sg budgets, the one it reserves for itself, inline constants, and every
    // vertex-input slot — the whole address space anything bound here can name.
    // Metal allows 31, so the cap is sg's rather than the API's; `k_argument_table_buffer_count` is where that is
    // said, with the static_assert that keeps it true.
    descriptor->setMaxBufferBindCount(NS::UInteger(k_argument_table_buffer_count));
    descriptor->setMaxSamplerStateBindCount(NS::UInteger(k_argument_table_sampler_count));
    descriptor->setInitializeBindings(true);
    descriptor->setLabel(ns_string("sg command list"));

    NS::Error* error = nullptr;
    _argument_table = _metal_context.device()->newArgumentTable(descriptor, &error);
    descriptor->release();

    // Thrown, not returned: this is a recording seam — `bind_group`, `bind_pipeline` — with no error channel of its
    // own, and a frame that cannot get an argument table has nothing useful left to record.
    // docs/error-handling.md reserves exceptions for exactly that: a failure the immediate caller cannot help with.
    if (_argument_table == nullptr)
        throw sg::exception(describe_error(error, "the metal device refused an argument table"));

    return _argument_table;
}

void metal_command_list::enter_native_scope()
{
    CC_ASSERT(!in_rendering_scope(), "a native scope may not be opened inside a rendering scope");

    // The declared accesses barrier inside sg's own encoder, which then waits on every earlier stage of the queue, so
    // the fence it updates stands after all of it.
    flush_barriers();
    auto* const encoder = compute_encoder();
    encoder->barrierAfterQueueStages(MTL::StageAll, k_compute_encoder_stages, MTL4::VisibilityOptionDevice);
    encoder->updateFence(_metal_context.native_scope_fence(), k_compute_encoder_stages);
    end_encoder();
    _native_scope_open = true;
}

void metal_command_list::end_encoder()
{
    if (_encoder == nullptr)
        return;

    // **The producer half of the queue barrier pair, per encoder rather than per list.**
    // An encoder-scoped barrier cannot reach across an encoder boundary, so what orders a dispatch here against a draw
    // in the render encoder that follows is this publish plus that encoder's own `barrierAfterQueueStages` wait.
    // On an M4 either half alone orders it, and `sg metal - a draw reads the vertex buffer a dispatch in the same list
    // wrote` fails once both are gone.
    // **It holds back every later stage, not the compute ones**: a publish to compute stages alone leaves the vertex
    // stage that reads the buffer free to start, which that test caught on the M4 with the wait removed.
    _encoder->barrierAfterStages(k_compute_encoder_stages, MTL::StageAll, MTL4::VisibilityOptionDevice);

    _encoder->endEncoding();
    _encoder->release();
    _encoder = nullptr;
}

MTL::Buffer* metal_command_list::retain_download_staging(metal_staging_ring::reservation const& staging)
{
    // An overflow buffer goes back with the epoch, which the copy out does not wait for: it runs from the commit's
    // feedback handler, and the host may have seen the fence long before.
    // One retain of its own is what keeps the bytes there until the copy has read them.
    // The ring's own buffer goes the same way when the ring is resized.
    return staging.buffer->retain();
}

cc::shared_ptr<cc::atomic<int>> metal_command_list::account_download_staging(metal_staging_ring::reservation const& staging)
{
    // A reservation inside the ring needs its span kept too, not only the buffer: it is charged to
    // the open epoch's copy count instead, and the ring will not hand those bytes out again until it drops to zero.
    if (staging.owned != nullptr)
        return nullptr;
    return _metal_context.download_ring().account_pending_copy();
}

void metal_command_list::pending_download::settle_staging()
{
    if (staging_retained != nullptr)
    {
        staging_retained->release();
        staging_retained = nullptr;
    }

    if (ring_copy != nullptr)
    {
        ring_copy->fetch_sub(1, std::memory_order_acq_rel);
        ring_copy = nullptr;
    }
}

void metal_command_list::abandon_recording()
{
    // The list's work never runs, so every resource it declared against is left exactly as it was.
    for (auto const& touched : _touched_buffers)
        static_cast<metal_buffer const&>(*touched).access().lock([&](metal_resource_access& a) { a.discard(_slot); });
    for (auto const& touched : _touched_textures)
        static_cast<metal_texture const&>(*touched).access().lock([&](metal_resource_access& a) { a.discard(_slot); });
    for (auto const& declared : _touched_accels)
        declared.storage->access().lock([&](metal_resource_access& a) { a.discard(_slot); });

    // And nothing will ever run the copy outs, so every future they would have settled is cancelled instead —
    // sg::bytes_future documents that as what a dropped recording list means.
    for (auto& download : _pending_downloads)
    {
        download.completion->push_error(cc::async_error::make_cancelled());
        download.settle_staging();
    }
    _pending_downloads.clear();

    release_queries_on_drop();
}

sg::impl::member_track metal_command_list::declare_buffer(raw_buffer_handle const& buffer,
                                                          pipeline_stage_flags stages,
                                                          access_flags access,
                                                          bool from_array_application)
{
    CC_ASSERT(buffer != nullptr, "cannot declare access on a null buffer");
    CC_ASSERT(!buffer->is_expired(), "a transient resource was used past its epoch");

    auto const& mtl_buffer = static_cast<metal_buffer const&>(*buffer);

    struct declared
    {
        sg::impl::member_track found;
        bool newly_pending = false;
        bool newly_recorded = false;
    };
    auto const d = mtl_buffer.access().lock(
        [&](metal_resource_access& a)
        {
            auto const found = a.declare(_slot, stages, access, from_array_application);
            return declared{.found = found,
                            .newly_pending = a.mark_pending_barrier(_slot),
                            .newly_recorded = a.mark_recorded(_slot)};
        });

    if (d.newly_recorded)
        _touched_buffers.push_back(buffer);
    if (d.newly_pending)
        _pending_buffers.push_back(buffer);
    if (d.found.member_write)
        ++_member_writes;
    return d.found;
}

sg::impl::member_track metal_command_list::declare_texture(raw_texture_handle const& texture,
                                                           pipeline_stage_flags stages,
                                                           access_flags access,
                                                           bool from_array_application)
{
    CC_ASSERT(texture != nullptr, "cannot declare access on a null texture");
    CC_ASSERT(!texture->is_expired(), "a transient resource was used past its epoch");

    auto const& mtl_texture = static_cast<metal_texture const&>(*texture);

    struct declared
    {
        sg::impl::member_track found;
        bool newly_pending = false;
        bool newly_recorded = false;
    };
    auto const d = mtl_texture.access().lock(
        [&](metal_resource_access& a)
        {
            auto const found = a.declare(_slot, stages, access, from_array_application);
            return declared{.found = found,
                            .newly_pending = a.mark_pending_barrier(_slot),
                            .newly_recorded = a.mark_recorded(_slot)};
        });

    if (d.newly_recorded)
        _touched_textures.push_back(texture);
    if (d.newly_pending)
        _pending_textures.push_back(texture);
    if (d.found.member_write)
        ++_member_writes;
    return d.found;
}

void metal_command_list::adopt_overflow_staging(metal_staging_ring::reservation const& staging)
{
    if (staging.owned == nullptr)
        return;

    // An overflow reservation brought its own buffer, which has to be resident like any other and freed with the epoch.
    _metal_context.residency().add(staging.owned);

    auto* const owned = staging.owned;
    auto& ctx = _metal_context;
    _metal_context.epochs().defer(
        [&ctx, owned]
        {
            ctx.residency().remove(owned);
            owned->release();
        });
}

void metal_command_list::declare_accel(std::shared_ptr<void const> owner,
                                       metal_accel_storage const& storage,
                                       pipeline_stage_flags stages,
                                       access_flags access)
{
    CC_ASSERT(owner != nullptr, "cannot declare access on a null acceleration structure");
    CC_ASSERT(storage.accel() != nullptr, "an acceleration structure was used after it expired");

    auto const [newly_pending, newly_recorded] = storage.access().lock(
        [&](metal_resource_access& a)
        {
            a.declare(_slot, stages, access);
            return cc::pair{a.mark_pending_barrier(_slot), a.mark_recorded(_slot)};
        });

    if (newly_recorded)
        _touched_accels.push_back({owner, &storage});
    if (newly_pending)
        _pending_accels.push_back({cc::move(owner), &storage});
}

void metal_command_list::flush_barriers()
{
    _skip_guard.check(_member_writes);

    if (_pending_buffers.empty() && _pending_textures.empty() && _pending_accels.empty())
        return;

    // One MTL4 barrier names stages rather than resources, so every resource's requirement for this op folds into a
    // single stage pair — which is also why the batch is collected first and emitted once.
    MTL::Stages after = 0;
    MTL::Stages before = 0;
    auto visibility = MTL4::VisibilityOptions(MTL4::VisibilityOptionNone);
    auto any = false;
    // the resources whose hazard this op settles, counted as dx12 and vulkan count one barrier each
    auto buffers_ordered = isize(0);
    auto textures_ordered = isize(0);

    for (auto const& buffer : _pending_buffers)
    {
        auto const& mtl_buffer = static_cast<metal_buffer const&>(*buffer);
        auto const barrier = mtl_buffer.access().lock([&](metal_resource_access& a) { return a.flush(_slot); });

        auto const translated = translate_barrier(barrier);
        if (!translated.needed)
            continue;

        any = true;
        ++buffers_ordered;
        after |= translated.after_stages;
        before |= translated.before_stages;
        visibility = MTL4::VisibilityOptions(visibility | translated.visibility);
    }

    for (auto const& texture : _pending_textures)
    {
        auto const& mtl_texture = static_cast<metal_texture const&>(*texture);
        auto const barrier = mtl_texture.access().lock([&](metal_resource_access& a) { return a.flush(_slot); });

        auto const translated = translate_barrier(barrier);
        if (!translated.needed)
            continue;

        any = true;
        ++textures_ordered;
        after |= translated.after_stages;
        before |= translated.before_stages;
        visibility = MTL4::VisibilityOptions(visibility | translated.visibility);
    }

    for (auto const& declared : _pending_accels)
    {
        auto const barrier = declared.storage->access().lock([&](metal_resource_access& a) { return a.flush(_slot); });

        auto const translated = translate_barrier(barrier);
        if (!translated.needed)
            continue;

        any = true;
        after |= translated.after_stages;
        before |= translated.before_stages;
        visibility = MTL4::VisibilityOptions(visibility | translated.visibility);
    }

    _pending_buffers.clear();
    _pending_textures.clear();
    _pending_accels.clear();

    if (!any)
        return;

    // **The barrier goes on whichever encoder is open**, and each is clamped to the stages it can name:
    // `barrierAfterEncoderStages` refuses any other, and with validation armed it aborts rather than warning.
    //
    // An encoder-scoped barrier orders work *within* that encoder, so a dependency crossing an encoder boundary — a
    // dispatch written and then read by a draw — is not what this emits at all.
    // That one is carried by the publish/wait pair each encoder opens and closes with, which is why `end_encoder`
    // publishes rather than leaving it to the end of the list.
    // So a mask clamping to nothing here is not a lost dependency: it is one the boundary pair already covers.
    ++_barriers_emitted;
    _stats.add(sg::stat::global_barriers);
    _stats.add(sg::stat::barrier_calls);
    _stats.add(sg::stat::buffer_barriers, buffers_ordered);
    _stats.add(sg::stat::texture_barriers, textures_ordered);

    if (_render_encoder == nullptr)
    {
        compute_encoder()->barrierAfterEncoderStages(clamp_to_compute_encoder(after), clamp_to_compute_encoder(before),
                                                     visibility);
        return;
    }

    // **A fragment-stage source has no barrier to be expressed as, so the pass is closed and opened again.**
    // `barrierAfterEncoderStages` on a render encoder rejects `MTLStageFragment` outright, and the clamp below would
    // quietly cut it down to the vertex stage — leaving a draw free to read what the previous draw's fragment shader
    // is still writing.
    // The boundary pair orders it instead, at the cost of resolving and reloading the attachments.
    //
    // Only a fragment source reaches this: a dispatch or a copy clamps to nothing here too, but it sits in another
    // encoder and is already ordered by the boundary it crossed.
    // So does a fragment write from an earlier render encoder — an earlier scope, or this one before a split — which
    // is every fragment source while this encoder has drawn nothing yet.
    if ((after & MTL::StageFragment) != 0 && _draws_in_render_encoder > 0)
    {
        suspend_render_encoder("a barrier after a fragment-stage write", split_remedy::split_scope_between_draws);
        return;
    }

    _render_encoder->barrierAfterEncoderStages(clamp_to_render_source(after), clamp_to_render_destination(before),
                                               visibility);
}

void metal_command_list::end_recording(bool will_submit)
{
    if (!_is_recording)
        return;
    _is_recording = false;

    // **A consumer barrier alone synchronizes nothing.** `barrierAfterQueueStages` at the head of an encoder waits on
    // queue work, and a `barrierAfterStages` is what publishes work to whatever follows — without it there is nothing
    // for that wait to find, and a write in one command buffer stays invisible to a read in the next.
    // That is the shape a decay rule hides on dx12 and a submission dependency hides nowhere: Metal wants both halves
    // spelled out.
    //
    // Each encoder publishes as it closes — `end_encoder` for the compute one, `raster_end_rendering` for the render
    // one — so a list that recorded work has already published it by the time it gets here.
    // A list that never opened an encoder has nothing to publish, which is what makes this only a close.
    end_encoder();
    clear_bound_groups();

    // After the last encoder, since a resolve has to follow everything it measures.
    if (will_submit)
        finalize_queries_before_close();

    _buffer->endCommandBuffer();
}

void metal_command_list::release_ownership()
{
    _buffer = nullptr;
    _allocator = nullptr;
}

void metal_command_list::transition_texture_layout(raw_texture_handle,
                                                   texture_layout,
                                                   cc::optional<subresource_range> const&)
{
    // Nothing to do, and that is the whole of it: a Metal texture has no layout to be in.
    //
    // dx12 and vulkan both emit a real barrier here, and the caller's `cmd.ensure_layout` exists for them.
    // Honouring it as a no-op rather than asserting is what lets portable code call it unconditionally, which is what
    // it is for.
}

void metal_command_list::upload_bytes_to_buffer(raw_buffer_handle buffer, cc::span<byte const> data, isize offset_in_bytes)
{
    // cmd.upload forwards straight to this seam with no checking at all, so the whole contract is the backend's.
    // Bounds are checked BEFORE the empty early-out, so an empty write at a bad offset is still a violation.
    CC_ASSERT(buffer != nullptr, "upload target buffer is null");
    CC_ASSERT(!buffer->is_expired(), "upload target is a transient resource used past its epoch");
    CC_ASSERT(buffer->usage().has(sg::buffer_usage::copy_dst), "upload target lacks copy_dst usage");
    CC_ASSERT(offset_in_bytes >= 0, "upload offset must be non-negative");
    CC_ASSERT(offset_in_bytes + isize(data.size()) <= buffer->size_in_bytes(), "upload range exceeds the buffer");

    if (data.empty())
        return;

    auto const staging = _metal_context.upload_ring().reserve(isize(data.size()));
    if (!staging.is_valid())
    {
        // The device refused the dedicated allocation this reservation needed.
        // An inline upload has no error channel of its own, so it goes on the deferred one and the copy is not
        // recorded — which is the only honest thing left.
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused inline "
                                                                                     "upload staging");
        return;
    }

    adopt_overflow_staging(staging);

    // The CPU write happens now, at record time, into memory the GPU reads when the copy runs.
    cc::memcpy(staging.bytes().data(), data.data(), size_t(data.size()));

    suspend_render_encoder("a copy");

    declare_buffer(buffer, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    auto const& mtl_buffer = static_cast<metal_buffer const&>(*buffer);
    compute_encoder()->copyFromBuffer(staging.buffer, NS::UInteger(staging.offset), mtl_buffer.buffer(),
                                      NS::UInteger(offset_in_bytes), NS::UInteger(data.size()));
}

void metal_command_list::upload_bytes_to_texture(raw_texture_handle texture,
                                                 cc::span<byte const> pixels,
                                                 subresource_index const& subresource,
                                                 texture_region const& region)
{
    CC_ASSERT(texture != nullptr, "upload target texture is null");
    CC_ASSERT(!texture->is_expired(), "upload target is a transient texture used past its epoch");
    CC_ASSERT(texture->usage().has(sg::texture_usage::copy_dst), "upload target texture lacks copy_dst usage");

    // The region arrives resolved: sg has defaulted it to the whole subresource, bounds-checked it, and skipped it
    // when empty.
    auto const layout = staging_layout_of(texture->description().format, region);
    CC_ASSERT(pixels.size() == layout.size_in_bytes, "pixel data size does not match the copy region");

    auto const staging = _metal_context.upload_ring().reserve(layout.size_in_bytes);
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused inline "
                                                                                     "texture upload staging");
        return;
    }
    adopt_overflow_staging(staging);

    cc::memcpy(staging.bytes().data(), pixels.data(), size_t(layout.size_in_bytes));

    suspend_render_encoder("a copy");

    declare_texture(texture, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    auto const& mtl_texture = static_cast<metal_texture const&>(*texture);
    compute_encoder()->copyFromBuffer(
        staging.buffer, NS::UInteger(staging.offset), NS::UInteger(layout.bytes_per_row),
        NS::UInteger(layout.bytes_per_image),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])),
        mtl_texture.texture(), NS::UInteger(subresource.array_layer), NS::UInteger(subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])));
}

sg::bytes_future metal_command_list::download_bytes_from_buffer(raw_buffer_handle buffer,
                                                                isize offset_in_bytes,
                                                                isize size_in_bytes)
{
    CC_ASSERT(buffer != nullptr, "download source buffer is null");
    CC_ASSERT(!buffer->is_expired(), "download source is a transient resource used past its epoch");
    CC_ASSERT(buffer->usage().has(sg::buffer_usage::copy_src), "download source lacks copy_src usage");
    CC_ASSERT(offset_in_bytes >= 0 && size_in_bytes >= 0, "download range must be non-negative");
    CC_ASSERT(offset_in_bytes + size_in_bytes <= buffer->size_in_bytes(), "download range exceeds the buffer");

    if (size_in_bytes == 0)
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_ready_completion());

    auto const staging = _metal_context.download_ring().reserve(size_in_bytes);
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused inline "
                                                                                     "download staging");
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_cancelled_completion());
    }

    adopt_overflow_staging(staging);

    suspend_render_encoder("a copy");

    declare_buffer(buffer, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    flush_barriers();

    auto const& mtl_buffer = static_cast<metal_buffer const&>(*buffer);
    compute_encoder()->copyFromBuffer(mtl_buffer.buffer(), NS::UInteger(offset_in_bytes), staging.buffer,
                                      NS::UInteger(staging.offset), NS::UInteger(size_in_bytes));

    // The destination the caller will read, and the node that says it is filled.
    auto destination = cc::pinned_data<byte>::create_uninitialized(size_in_bytes);
    auto completion = cc::make_async_manual<cc::unit>();

    // The copy out of the ring runs from the commit's own feedback handler, which fires once the GPU has finished the
    // command buffer this copy was recorded into.
    //
    // **No readback actor here**, where the other two backends have one: MTL4CommitFeedback already calls us at the
    // one moment this needs, so a thread of its own would buy nothing.
    // `block_until_transfers_drained` is what waits on the outstanding ones, which is the hook sg provides for exactly
    // this — an epoch deferral would not do, since a drain waits without advancing and an open epoch's
    // payload never runs.
    //
    // **The copy-out holds the destination**, sharing its owner rather than borrowing a span into it.
    // A caller is free to drop the future before its epoch retires — nothing in sg says otherwise — and a bare span
    // would then be written into freed memory, which shows up as heap corruption somewhere else entirely.
    _pending_downloads.push_back({.copy_out =
                                      [staging, destination, size_in_bytes, completion]() mutable
                                  {
                                      cc::memcpy(destination.data(), staging.bytes().data(), size_t(size_in_bytes));
                                      completion->push_value(cc::unit{});
                                  },
                                  .completion = completion,
                                  .staging_retained = retain_download_staging(staging),
                                  .ring_copy = account_download_staging(staging)});

    return sg::bytes_future(cc::pinned_data<byte const>(cc::move(destination)), cc::move(completion));
}

sg::bytes_future metal_command_list::download_bytes_from_texture(raw_texture_handle texture,
                                                                 subresource_index const& subresource,
                                                                 texture_region const& region)
{
    CC_ASSERT(texture != nullptr, "download source texture is null");
    CC_ASSERT(!texture->is_expired(), "download source is a transient texture used past its epoch");
    CC_ASSERT(texture->usage().has(sg::texture_usage::copy_src), "download source texture lacks copy_src usage");

    auto const layout = staging_layout_of(texture->description().format, region);
    if (layout.size_in_bytes == 0)
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_ready_completion());

    auto const staging = _metal_context.download_ring().reserve(layout.size_in_bytes);
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused inline "
                                                                                     "texture download staging");
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_cancelled_completion());
    }
    adopt_overflow_staging(staging);

    suspend_render_encoder("a copy");

    declare_texture(texture, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    flush_barriers();

    auto const& mtl_texture = static_cast<metal_texture const&>(*texture);
    compute_encoder()->copyFromTexture(
        mtl_texture.texture(), NS::UInteger(subresource.array_layer), NS::UInteger(subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])),
        staging.buffer, NS::UInteger(staging.offset), NS::UInteger(layout.bytes_per_row),
        NS::UInteger(layout.bytes_per_image));

    auto destination = cc::pinned_data<byte>::create_uninitialized(layout.size_in_bytes);
    auto completion = cc::make_async_manual<cc::unit>();
    auto const size = layout.size_in_bytes;

    _pending_downloads.push_back({.copy_out =
                                      [staging, destination, size, completion]() mutable
                                  {
                                      cc::memcpy(destination.data(), staging.bytes().data(), size_t(size));
                                      completion->push_value(cc::unit{});
                                  },
                                  .completion = completion,
                                  .staging_retained = retain_download_staging(staging),
                                  .ring_copy = account_download_staging(staging)});

    return sg::bytes_future(cc::pinned_data<byte const>(cc::move(destination)), cc::move(completion));
}

void metal_command_list::copy_buffer_region(raw_buffer_handle src,
                                            raw_buffer_handle dst,
                                            isize src_offset_in_bytes,
                                            isize dst_offset_in_bytes,
                                            isize size_in_bytes)
{
    CC_ASSERT(src != nullptr && dst != nullptr, "a copy needs both buffers");
    CC_ASSERT(size_in_bytes >= 0, "copy size must be non-negative");
    CC_ASSERT(src_offset_in_bytes >= 0 && dst_offset_in_bytes >= 0, "copy offsets must be non-negative");
    CC_ASSERT(src_offset_in_bytes + size_in_bytes <= src->size_in_bytes(), "copy source range exceeds the buffer");
    CC_ASSERT(dst_offset_in_bytes + size_in_bytes <= dst->size_in_bytes(), "copy dest range exceeds the buffer");
    CC_ASSERT(src->usage().has(sg::buffer_usage::copy_src), "copy source lacks copy_src usage");
    CC_ASSERT(dst->usage().has(sg::buffer_usage::copy_dst), "copy dest lacks copy_dst usage");

    // Bounds are checked before this, so an empty copy at a bad offset is still a contract violation.
    if (size_in_bytes == 0)
        return;

    auto const& mtl_src_check = static_cast<metal_buffer const&>(*src);
    auto const& mtl_dst_check = static_cast<metal_buffer const&>(*dst);
    auto const same_resource = mtl_src_check.buffer() == mtl_dst_check.buffer();
    if (same_resource)
        CC_ASSERT(dst_offset_in_bytes + size_in_bytes <= src_offset_in_bytes
                      || src_offset_in_bytes + size_in_bytes <= dst_offset_in_bytes,
                  "source and destination ranges overlap in a same-buffer copy");

    suspend_render_encoder("a copy");

    // A self-copy reads and writes one resource, so it declares a single combined access and produces one barrier.
    //
    // **Declaring it twice is the trap**, and it is silent: the tracker then treats the read and the write as two ops
    // on one resource, so the read is recorded as already ordered against the write it actually precedes.
    // The next op's read of the written range then needs no barrier by the tracker's reckoning, and reads what was
    // there before the copy.
    // Nothing reports it — the copy is encoded, the data is simply stale.
    if (same_resource)
        declare_buffer(src, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read | sg::access_flag::copy_write);
    else
    {
        declare_buffer(src, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
        declare_buffer(dst, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    }
    flush_barriers();

    auto const& mtl_src = static_cast<metal_buffer const&>(*src);
    auto const& mtl_dst = static_cast<metal_buffer const&>(*dst);

    compute_encoder()->copyFromBuffer(mtl_src.buffer(), NS::UInteger(src_offset_in_bytes), mtl_dst.buffer(),
                                      NS::UInteger(dst_offset_in_bytes), NS::UInteger(size_in_bytes));
}

void metal_command_list::copy_fill_buffer(raw_buffer_handle const& dst, isize offset_in_bytes, isize size_in_bytes, u32 value)
{
    auto const byte_value = value & 0xffu;
    if (value != byte_value * 0x01010101u)
    {
        sg::command_list::copy_fill_buffer(dst, offset_in_bytes, size_in_bytes, value);
        return;
    }
    CC_ASSERT(!dst->is_expired(), "fill target is a transient buffer used past its epoch");

    suspend_render_encoder("a fill");
    declare_buffer(dst, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    auto const& mtl_dst = static_cast<metal_buffer const&>(*dst);
    compute_encoder()->fillBuffer(
        mtl_dst.buffer(), NS::Range(NS::UInteger(offset_in_bytes), NS::UInteger(size_in_bytes)), uint8_t(byte_value));
}

void metal_command_list::debug_marker_begin(cc::string_view name, bool inside_rendering)
{
    if (inside_rendering)
        return;
    auto const scope = autorelease_scope();
    end_encoder();
    _buffer->pushDebugGroup(ns_string(name));
}

void metal_command_list::debug_marker_end(bool inside_rendering)
{
    if (inside_rendering)
        return;
    end_encoder();
    _buffer->popDebugGroup();
}

void metal_command_list::debug_marker_insert(cc::string_view name, bool inside_rendering)
{
    // MTL4's command buffer has no signpost of its own, so a point is a group of nothing.
    if (inside_rendering)
        return;
    auto const scope = autorelease_scope();
    end_encoder();
    _buffer->pushDebugGroup(ns_string(name));
    _buffer->popDebugGroup();
}

void metal_command_list::copy_buffer_to_texture(raw_buffer_handle src,
                                                isize src_offset_in_bytes,
                                                isize src_row_pitch_in_bytes,
                                                raw_texture_handle dst,
                                                subresource_index const& subresource,
                                                texture_region const& region)
{
    CC_ASSERT(!src->is_expired(), "copy source is a transient buffer used past its epoch");
    CC_ASSERT(!dst->is_expired(), "copy target is a transient texture used past its epoch");

    suspend_render_encoder("a copy");

    declare_buffer(src, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    declare_texture(dst, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    // Metal counts a block-compressed row as a row of blocks, the same unit sg's pitch is in.
    auto const extent = isize(sg::format_block_extent(dst->description().format));
    auto const rows = (isize(region.size[1]) + extent - 1) / extent;

    auto const& mtl_src = static_cast<metal_buffer const&>(*src);
    auto const& mtl_dst = static_cast<metal_texture const&>(*dst);
    compute_encoder()->copyFromBuffer(
        mtl_src.buffer(), NS::UInteger(src_offset_in_bytes), NS::UInteger(src_row_pitch_in_bytes),
        NS::UInteger(src_row_pitch_in_bytes * rows),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])),
        mtl_dst.texture(), NS::UInteger(subresource.array_layer), NS::UInteger(subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])));
}

void metal_command_list::copy_texture_to_buffer(raw_texture_handle src,
                                                subresource_index const& subresource,
                                                texture_region const& region,
                                                raw_buffer_handle dst,
                                                isize dst_offset_in_bytes,
                                                isize dst_row_pitch_in_bytes)
{
    CC_ASSERT(!src->is_expired(), "copy source is a transient texture used past its epoch");
    CC_ASSERT(!dst->is_expired(), "copy target is a transient buffer used past its epoch");

    suspend_render_encoder("a copy");

    declare_texture(src, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    declare_buffer(dst, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    // Metal counts a block-compressed row as a row of blocks, the same unit sg's pitch is in.
    auto const extent = isize(sg::format_block_extent(src->description().format));
    auto const rows = (isize(region.size[1]) + extent - 1) / extent;

    auto const& mtl_src = static_cast<metal_texture const&>(*src);
    auto const& mtl_dst = static_cast<metal_buffer const&>(*dst);
    compute_encoder()->copyFromTexture(
        mtl_src.texture(), NS::UInteger(subresource.array_layer), NS::UInteger(subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])),
        mtl_dst.buffer(), NS::UInteger(dst_offset_in_bytes), NS::UInteger(dst_row_pitch_in_bytes),
        NS::UInteger(dst_row_pitch_in_bytes * rows));
}

void metal_command_list::copy_texture_to_texture(raw_texture_handle src,
                                                 subresource_index const& src_subresource,
                                                 texture_region const& region,
                                                 raw_texture_handle dst,
                                                 subresource_index const& dst_subresource,
                                                 tg::pos3i dst_offset)
{
    CC_ASSERT(!src->is_expired(), "copy source is a transient texture used past its epoch");
    CC_ASSERT(!dst->is_expired(), "copy target is a transient texture used past its epoch");

    suspend_render_encoder("a copy");

    declare_texture(src, sg::pipeline_stage_flag::copy, sg::access_flag::copy_read);
    declare_texture(dst, sg::pipeline_stage_flag::copy, sg::access_flag::copy_write);
    flush_barriers();

    auto const& mtl_src = static_cast<metal_texture const&>(*src);
    auto const& mtl_dst = static_cast<metal_texture const&>(*dst);
    compute_encoder()->copyFromTexture(
        mtl_src.texture(), NS::UInteger(src_subresource.array_layer), NS::UInteger(src_subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])),
        mtl_dst.texture(), NS::UInteger(dst_subresource.array_layer), NS::UInteger(dst_subresource.mip_level),
        MTL::Origin(NS::UInteger(dst_offset[0]), NS::UInteger(dst_offset[1]), NS::UInteger(dst_offset[2])));
}

void metal_command_list::compute_bind_pipeline(compute_pipeline const& pipeline)
{
    auto const& mtl_pipeline = static_cast<metal_compute_pipeline const&>(pipeline);
    _bound_compute = &mtl_pipeline;
    rebind_inline_constants(static_cast<metal_pipeline_layout const*>(mtl_pipeline.layout().get()));
    bind_layout_samplers(static_cast<metal_pipeline_layout const*>(mtl_pipeline.layout().get()));
    _bound_layout = static_cast<metal_pipeline_layout const*>(mtl_pipeline.layout().get());
    bind_debug_window(mtl_pipeline.footprint());

    auto* const encoder = compute_encoder();
    encoder->setComputePipelineState(mtl_pipeline.state());
    encoder->setArgumentTable(argument_table());
}

void metal_command_list::bind_group_to_table(int group_index, binding_group const& group)
{
    CC_ASSERT(group_index >= 0 && group_index < sg::max_binding_groups, "group index is out of range");

    auto const& mtl_group = static_cast<metal_binding_group const&>(group);

    // A layout that pins a group index may only ever be bound there, which is what makes a shader compiled against it
    // read the table slot it expects.
    if (auto const pinned = mtl_group.layout().group_index(); pinned.has_value())
        CC_ASSERT(int(pinned.value()) == group_index, "this binding group's layout pins it to a different group index");

    // The group's schema must be the one the bound pipeline's layout declared at this slot.
    // Metal binds an address rather than a descriptor table, so a mismatch is not a bind-time error anywhere below —
    // the shader simply reads an argument buffer laid out to a different schema.
    // libs/graphics/shaped-graphics/docs/concepts/bindings.md says every backend carries this check.
    CC_ASSERT(_bound_layout != nullptr, "bind a pipeline before binding its groups");
    auto const& declared = _bound_layout->description().groups;
    CC_ASSERT(group_index < isize(declared.size()), "the bound pipeline layout declares no group at this slot");
    CC_ASSERTF(declared[group_index].get() == &mtl_group.layout(), "{}",
               sg::impl::describe_layout_mismatch(group_index, declared[group_index].get(), &mtl_group.layout()));

    // The group's argument buffer address goes into the table's buffer slot, which IS the MSL [[buffer(N)]] index.
    argument_table()->setAddress(mtl_group.argument_address(), NS::UInteger(group_index));

    // The group is held rather than its contents copied: an op reads its resources and its arrays through it.
    // Copying a bindless array would cost O(capacity) at every bind, which a loop rebinding per dispatch pays per op.
    auto owner = mtl_group.weak_from_this().lock();
    if (owner != nullptr && (_bound_keep_alive.empty() || _bound_keep_alive.back() != owner))
        _bound_keep_alive.push_back(cc::move(owner));
    _bound_groups[group_index] = &mtl_group;
}

void metal_command_list::compute_bind_group(int group_index, binding_group const& group)
{
    bind_group_to_table(group_index, group);
}

void metal_command_list::compute_dispatch(int x, int y, int z)
{
    CC_ASSERT(_bound_compute != nullptr, "a dispatch needs a bound compute pipeline");
    CC_ASSERT(x >= 0 && y >= 0 && z >= 0, "dispatch dimensions must be non-negative");
    CC_ASSERTF(x <= sg::max_dispatch_groups_per_dimension && y <= sg::max_dispatch_groups_per_dimension
                   && z <= sg::max_dispatch_groups_per_dimension,
               "dispatch of ({}, {}, {}) groups exceeds the {} per dimension every backend allows", x, y, z,
               sg::max_dispatch_groups_per_dimension);

    if (x == 0 || y == 0 || z == 0)
        return;

    place_inline_constants();

    // Everything the bound groups name is read by this dispatch, so it is declared now rather than at bind time: a
    // group bound and then rebound before any dispatch never ran, and should leave no barrier behind.
    declare_bound_groups(sg::pipeline_stage_flag::compute, &_bound_compute->footprint());

    // The array bindings are declared from what the caller said rather than from what is bound, and they join the
    // same flush so one op emits one barrier.
    declare_array_accesses(&_bound_compute->footprint(), _bound_compute, sg::pipeline_stage_flag::compute,
                           _compute_arrays);
    flush_barriers();
    bind_software_trace();

    auto const size = _bound_compute->workgroup_size();
    auto const group = MTL::Size(NS::UInteger(size.x), NS::UInteger(size.y), NS::UInteger(size.z));
    // a pipeline dispatched by threads alone runs exactly the grid's threads, which its last workgroups are cut to
    if (_bound_compute->is_dispatched_by_threads())
        compute_encoder()->dispatchThreads(
            MTL::Size(NS::UInteger(_dispatch_grid[0]), NS::UInteger(_dispatch_grid[1]), NS::UInteger(_dispatch_grid[2])),
            group);
    else
        compute_encoder()->dispatchThreadgroups(MTL::Size(NS::UInteger(x), NS::UInteger(y), NS::UInteger(z)), group);
}

void metal_command_list::compute_dispatch_indirect(raw_buffer_handle const& args, isize offset_in_bytes)
{
    CC_ASSERT(_bound_compute != nullptr, "a dispatch needs a bound compute pipeline");

    place_inline_constants();

    // Metal fetches an indirect dispatch's arguments in the dispatch stage itself, which `draw_indirect` maps to.
    declare_buffer(args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_bound_groups(sg::pipeline_stage_flag::compute, &_bound_compute->footprint());
    declare_array_accesses(&_bound_compute->footprint(), _bound_compute, sg::pipeline_stage_flag::compute,
                           _compute_arrays);
    flush_barriers();
    bind_software_trace();

    auto const& mtl_buffer = static_cast<metal_buffer const&>(*args);
    auto const size = _bound_compute->workgroup_size();
    compute_encoder()->dispatchThreadgroups(MTL::GPUAddress(mtl_buffer.gpu_address() + u64(offset_in_bytes)),
                                            MTL::Size(NS::UInteger(size.x), NS::UInteger(size.y), NS::UInteger(size.z)));
}

void metal_command_list::bind_layout_samplers(metal_pipeline_layout const* layout)
{
    if (layout == nullptr)
        return;
    for (auto const& s : layout->bound_samplers())
        argument_table()->setSamplerState(s.id, NS::UInteger(s.slot));
}

void metal_command_list::rebind_inline_constants(metal_pipeline_layout const* layout)
{
    if (_bound_layout == layout)
        return; // the same layout keeps its block, which is what lets a pipeline swap preserve what was set

    auto const block_size = layout != nullptr ? layout->inline_constants_size() : 0;
    _inline_constants = cc::vector<byte>::create_filled(block_size, byte(0));
    _inline_constants_dirty = block_size > 0;
    _inline_constants_placed = false;
}

void metal_command_list::set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset)
{
    CC_ASSERT(_bound_layout != nullptr, "bind a pipeline before setting inline constants");

    auto const block_size = _bound_layout->inline_constants_size();
    CC_ASSERT(block_size > 0, "the bound pipeline layout declares no inline_constants block");
    CC_ASSERT(data.size() % 4 == 0, "inline-constants payload size must be a multiple of 4 bytes");

    auto const off = offset.value_or(0);
    CC_ASSERT(off >= 0 && off % 4 == 0, "inline-constants offset must be non-negative and a multiple of 4");
    if (offset.has_value())
        CC_ASSERT(off + data.size() <= block_size, "partial inline-constants update exceeds the declared block size");
    else
        CC_ASSERT(data.size() == block_size, "full inline-constants replace must match the declared block size");

    // Only the shadow moves here; where the block lands is the next dispatch or draw's business.
    // That is what makes a partial update possible at all — there is nothing to patch in a span already handed over.
    if (!data.empty())
        cc::memcpy(_inline_constants.data() + off, data.data(), size_t(data.size()));
    _inline_constants_dirty = true;
}

void metal_command_list::place_inline_constants()
{
    if (_bound_layout == nullptr || _bound_layout->inline_constants_size() == 0)
        return;

    // **An unchanged block is bound again at the address it already has**, the way webgpu re-binds an unchanged page
    // placement: a list that sets the same constants for every draw stages one block rather than one per draw.
    if (!_inline_constants_dirty && _inline_constants_placed)
        return;

    // A fresh span per changed block, never a rewrite in place: the address a previous draw was recorded against is
    // still what that draw will read.
    auto const staging = _metal_context.upload_ring().reserve(_inline_constants.size());
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "inline constants could not be staged: the metal device refused a "
                                             "one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);

    cc::memcpy(staging.bytes().data(), _inline_constants.data(), size_t(_inline_constants.size()));
    argument_table()->setAddress(staging.buffer->gpuAddress() + u64(staging.offset),
                                 NS::UInteger(k_inline_constants_buffer_index));

    _inline_constants_dirty = false;
    _inline_constants_placed = true;
}

void metal_command_list::compute_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset)
{
    set_inline_constants(data, offset);
}

u32 metal_command_list::compute_declare_array_buffer_access(cc::string_view binding_name,
                                                            cc::span<array_buffer_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_buffer_access requires a binding name");

    auto const id = next_array_declaration_id();
    _compute_arrays.declare_buffers(id, binding_name, elements);
    return id;
}

u32 metal_command_list::compute_declare_array_texture_access(cc::string_view binding_name,
                                                             cc::span<array_texture_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_texture_access requires a binding name");

    auto const id = next_array_declaration_id();
    _compute_arrays.declare_textures(id, binding_name, elements);
    return id;
}

void metal_command_list::withdraw_array_declaration(u32 id)
{
    if (!_compute_arrays.withdraw(id))
        (void)_raster_arrays.withdraw(id);
}

void metal_command_list::declare_array_accesses(sg::impl::pipeline_footprint const* footprint,
                                                void const* pipeline,
                                                sg::pipeline_stage_flags op_stages,
                                                sg::impl::array_declaration_book& book)
{
    // Which elements of an array a shader indexes cannot be inferred, so the caller declares them, for as long as it likes.
    // The arrays are read through the retained groups, whose addresses are their identities for the whole list.
    _array_sites.clear();
    for (auto group = 0; group < int(sg::max_binding_groups); ++group)
        if (auto const* const bound_group = _bound_groups[group]; bound_group != nullptr)
            for (auto const& array : bound_group->array_bindings())
                _array_sites.push_back({.group = bound_group, .group_index = group, .array = &array});
    if (_array_sites.empty())
        return;

    // An MTL4 barrier names stages and never a resource, so covering every element still costs one barrier.
    using array_binding = metal_binding_group::array_binding;
    using array_element = metal_binding_group::array_element;
    auto const skipped = book.apply(
        cc::span<sg::impl::array_site<array_binding> const>(_array_sites), footprint, pipeline, op_stages, _member_writes,
        _stats, [&](array_element const& element, sg::pipeline_stage_flags stages, sg::access_flags access)
        { return declare_buffer(element.buffer, stages, access, true); },
        [&](array_element const& element, sg::pipeline_stage_flags stages, sg::access_flags access, sg::texture_layout)
        { return declare_texture(element.texture, stages, access, true); },
        [&](array_binding const&, array_element const& element, sg::impl::array_plan const& plan)
        {
            if (element.buffer != nullptr)
                declare_buffer(element.buffer, plan.stages, plan.cover_access);
            else
                declare_texture(element.texture, plan.stages, plan.cover_access);
        });
    _skip_guard.arm(skipped, _member_writes);
}

void metal_command_list::raster_bind_vertex_buffers(int first_slot, cc::span<vertex_buffer_view const> views)
{
    CC_ASSERT(in_rendering_scope(), "binding vertex buffers needs an open rendering scope");
    CC_ASSERT(first_slot >= 0, "a vertex buffer slot must be non-negative");
    CC_ASSERT(first_slot + views.size() <= sg::max_vertex_buffers, "vertex buffer slot is past sg's budget");

    for (auto i = isize(0); i < views.size(); ++i)
    {
        auto const& view = views[i];
        CC_ASSERT(view.buffer != nullptr, "a vertex_buffer_view always binds a buffer");
        CC_ASSERT(view.buffer->usage().has(sg::buffer_usage::vertex_buffer), "the bound buffer lacks vertex usage");
        CC_ASSERT(view.offset_in_bytes >= 0 && view.offset_in_bytes <= view.buffer->size_in_bytes(),
                  "the vertex_buffer_view's offset is outside the buffer");

        auto const slot = first_slot + i;

        // The stride is pipeline state on Metal, baked into the vertex descriptor, so a view carrying a different one
        // is a mismatch nothing below would report — the fetch simply reads the pipeline's stride.
        // A polyfilled geometry stage or tessellation reads the buffers in a compute pass or a mesh stage instead, by a
        // stride its shader holds.
        if (_bound_raster != nullptr && _bound_raster->mesh_polyfill() == nullptr
            && _bound_raster->tessellation_polyfill() == nullptr && _bound_raster->geometry_mesh_corners() == 0)
        {
            auto const strides = _bound_raster->vertex_strides();
            CC_ASSERT(slot < strides.size(), "the bound raster pipeline declares no vertex input slot here");
            CC_ASSERT(view.stride_in_bytes == strides[slot], "the vertex_buffer_view's stride is not the one the bound "
                                                             "pipeline's vertex input declares for this slot");
        }

        auto const& mtl_buffer = static_cast<metal_buffer const&>(*view.buffer);
        argument_table()->setAddress(mtl_buffer.gpu_address() + u64(view.offset_in_bytes),
                                     NS::UInteger(k_vertex_buffer_base_index + slot));

        while (_bound_vertex_buffers.size() <= slot)
        {
            _bound_vertex_buffers.push_back(nullptr);
            _bound_vertex_addresses.push_back(0);
        }
        _bound_vertex_buffers[slot] = view.buffer;
        _bound_vertex_addresses[slot] = mtl_buffer.gpu_address() + u64(view.offset_in_bytes);
    }
}

u32 metal_command_list::raster_declare_array_buffer_access(cc::string_view binding_name,
                                                           cc::span<array_buffer_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_buffer_access requires a binding name");

    auto const id = next_array_declaration_id();
    _raster_arrays.declare_buffers(id, binding_name, elements);
    return id;
}

u32 metal_command_list::raster_declare_array_texture_access(cc::string_view binding_name,
                                                            cc::span<array_texture_access const> elements)
{
    CC_ASSERT(!binding_name.empty(), "declare_array_texture_access requires a binding name");

    auto const id = next_array_declaration_id();
    _raster_arrays.declare_textures(id, binding_name, elements);
    return id;
}

void metal_command_list::raster_bind_index_buffer(index_buffer_view const& view)
{
    CC_ASSERT(in_rendering_scope(), "binding an index buffer needs an open rendering scope");
    CC_ASSERT(view.buffer != nullptr, "an index_buffer_view always binds a buffer");
    CC_ASSERT(view.buffer->usage().has(sg::buffer_usage::index_buffer), "the bound buffer lacks index usage");
    CC_ASSERT(view.offset_in_bytes >= 0 && view.offset_in_bytes <= view.buffer->size_in_bytes(),
              "the index_buffer_view's offset is outside the buffer");
    CC_ASSERT(view.offset_in_bytes % sg::index_buffer_offset_alignment == 0,
              "an index_buffer_view's offset must be 4-byte aligned — see sg::index_buffer_offset_alignment");

    auto const remaining = view.buffer->size_in_bytes() - view.offset_in_bytes;
    auto const covered = view.size_in_bytes < 0 ? remaining : view.size_in_bytes;
    CC_ASSERT(covered <= remaining, "the index_buffer_view's range exceeds the buffer");

    auto const& mtl_buffer = static_cast<metal_buffer const&>(*view.buffer);

    // Not bound on the encoder at all: MTL4 takes the index buffer as an address on the draw itself, so what a bind
    // does here is remember what the next `drawIndexedPrimitives` will be handed.
    _bound_index_buffer = view.buffer;
    _index_address = mtl_buffer.gpu_address() + u64(view.offset_in_bytes);
    _index_size_in_bytes = covered;
    _index_format = view.format;
    _index_view_offset_in_bytes = view.offset_in_bytes;
}


void metal_command_list::raster_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset)
{
    CC_ASSERT(in_rendering_scope(), "setting inline constants needs an open rendering scope");
    set_inline_constants(data, offset);
}


void metal_command_list::raster_draw_indexed(draw_indexed_config const& config)
{
    CC_ASSERT(in_rendering_scope(), "an indexed draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr, "an indexed draw needs a bound raster pipeline");
    CC_ASSERT(_bound_index_buffer != nullptr, "an indexed draw needs a bound index buffer");
    CC_ASSERT(config.index_range.offset >= 0 && config.index_range.size >= 0, "the index range must be non-negative");
    CC_ASSERT(config.instance_range.offset >= 0 && config.instance_range.size >= 0, "the instance range must be "
                                                                                    "non-negative");

    auto const index_size = sg::index_size_in_bytes(_index_format);
    auto const first_byte = config.index_range.offset * index_size;
    CC_ASSERT(first_byte + config.index_range.size * index_size <= _index_size_in_bytes,
              "the indexed draw reads past the bound index buffer's range");

    // **An index fetch starts on a 4-byte boundary**, and `index_range.offset` counts indices rather than bytes — so
    // an aligned view is not enough on its own.
    // **This backend is the reason the rule exists.** MTL4's draw takes no first-index of its own, so the offset is
    // folded into the address, and Metal answers a misaligned one by drawing part of the mesh with no error and no
    // validation message — where D3D12 and Vulkan simply take it.
    CC_ASSERT(sg::is_aligned_index_fetch(_index_format, _index_view_offset_in_bytes, config.index_range.offset),
              "an odd first index into a 16-bit index buffer starts the fetch off a 4-byte boundary. Use an even "
              "first index, or 32-bit indices — sg::is_aligned_index_fetch answers it without asserting");

    if (config.index_range.size == 0 || config.instance_range.size == 0)
        return;

    declare_raster_draw(true);
    resume_render_encoder();

    // The address and the length are the range left from the first index, which is what Metal bounds-checks against.
    _render_encoder->drawIndexedPrimitives(
        primitive_type_of(_bound_raster->topology()), NS::UInteger(config.index_range.size),
        index_type_of(_index_format), MTL::GPUAddress(_index_address + u64(first_byte)),
        NS::UInteger(_index_size_in_bytes - first_byte), NS::UInteger(config.instance_range.size),
        NS::Integer(config.vertex_offset), NS::UInteger(config.instance_range.offset));
    ++_draws_in_render_encoder;
}

void metal_command_list::raster_draw_indexed_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count)
{
    CC_ASSERT(in_rendering_scope(), "an indirect draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr, "an indirect draw needs a bound raster pipeline");
    CC_ASSERT(_bound_index_buffer != nullptr, "an indirect indexed draw needs a bound index buffer");
    static_assert(sizeof(sg::draw_indexed_args) == sizeof(MTL::DrawIndexedPrimitivesIndirectArguments));

    // Metal fetches the arguments in the vertex stage's own front end, which `draw_indirect` maps to.
    declare_buffer(args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw(true);
    resume_render_encoder();

    // MTL4 draws one record per call; a record's first index counts from the bound view, as `indexStart` does.
    auto const& mtl_buffer = static_cast<metal_buffer const&>(*args);
    auto const stride = u64(sizeof(sg::draw_indexed_args));
    for (auto i = isize(0); i < count; ++i)
    {
        _render_encoder->drawIndexedPrimitives(
            primitive_type_of(_bound_raster->topology()), index_type_of(_index_format), MTL::GPUAddress(_index_address),
            NS::UInteger(_index_size_in_bytes),
            MTL::GPUAddress(mtl_buffer.gpu_address() + u64(offset_in_bytes) + u64(i) * stride));
        ++_draws_in_render_encoder;
    }
}

void metal_command_list::bind_debug_window(sg::impl::pipeline_footprint const& footprint)
{
    if (!sg::impl::debug_windows::k_enabled)
        return;
    _bound_debug_window = _metal_context.debug_windows().window_for_recording(!footprint.debug_stages().is_empty());
    auto const& window = static_cast<metal_buffer const&>(*_bound_debug_window);
    argument_table()->setAddress(window.gpu_address(), NS::UInteger(k_debug_window_buffer_index));
}

void metal_command_list::bind_software_trace()
{
    if (_bound_layout == nullptr || !_bound_layout->traces_in_software())
        return;
    u32 roots[sg::impl::software_trace_roots] = {};
    auto const bases = _bound_layout->acceleration_bases();
    for (auto g = isize(0); g < bases.size() && g < isize(sg::max_binding_groups); ++g)
        if (_bound_groups[g] != nullptr)
            for (auto k = isize(0); k < _bound_groups[g]->acceleration_roots().size(); ++k)
            {
                auto const at = bases[g] + k;
                CC_ASSERT(at < sg::impl::software_trace_roots, "a pipeline traces at most 16 acceleration members in "
                                                               "software");
                roots[at] = _bound_groups[g]->acceleration_roots()[k];
            }

    // the pool is host-written at record time and never moves, so its address is all a dispatch needs of it
    argument_table()->setAddress(_metal_context.metal_pool().storage().gpu_address,
                                 NS::UInteger(k_acceleration_pool_buffer_index));
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(roots)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, "the software walk's roots could "
                                                                                     "not be staged");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), roots, sizeof(roots));
    argument_table()->setAddress(staging.buffer->gpuAddress() + u64(staging.offset),
                                 NS::UInteger(k_acceleration_roots_buffer_index));
}

void metal_command_list::declare_bound_groups(pipeline_stage_flags stages, sg::impl::pipeline_footprint const* footprint)
{
    // every op declares it, so none starts while the window is still being reset, and appends never wait on each other
    if (_bound_debug_window != nullptr)
    {
        auto const writing = footprint != nullptr ? footprint->debug_stages() : pipeline_stage_flags{};
        declare_buffer(_bound_debug_window, writing.is_empty() ? stages : writing, sg::access_flag::shader_append);
    }

    // **Each binding is declared with what the code does to it**, which is what makes a read after a read free and
    // an untouched binding cost nothing.
    // Without a footprint that is its view class, as if every writable view were written.
    // libs/graphics/shaped-graphics/docs/concepts/barriers.md is explicit that a bind emits nothing, and that reads do
    // not order against each other.
    for (auto group = 0; group < int(sg::max_binding_groups); ++group)
    {
        auto const* const bound_group = _bound_groups[group];
        if (bound_group == nullptr)
            continue;
        for (auto const& bound : bound_group->bound_buffers())
            if (auto const a = sg::access_at(footprint, group, bound.binding, bound.bound_as, stages); a.has_value())
                declare_buffer(bound.buffer, a.value().stages, a.value().access);
        for (auto const& bound : bound_group->bound_textures())
            if (auto const a = sg::access_at(footprint, group, bound.binding, bound.bound_as, stages); a.has_value())
                declare_texture(bound.texture, a.value().stages, a.value().access);
    }

    // A bound acceleration structure is read and never written by the work that traces it, which is why this one
    // declare is narrower than the two above.
    for (auto const* const bound_group : _bound_groups)
        if (bound_group != nullptr)
            for (auto const& bound : bound_group->bound_tlases())
                declare_traced(bound, stages);
}

void metal_command_list::declare_traced(tlas_handle const& bound, pipeline_stage_flags stages)
{
    declare_accel(bound, static_cast<metal_tlas const&>(*bound).storage(), stages, sg::access_flag::accel_read);
    // A BLAS a refit may rewrite is read by the trace too, which is what orders a refit against it.
    for (auto const& u : sg::impl::updatable_blases_of(*bound))
        if (auto const blas = u.blas.lock())
            declare_accel(blas, static_cast<metal_blas const&>(*blas).storage(), stages, sg::access_flag::accel_read);
}

void metal_command_list::raster_prepare_group(raster_pipeline const& pipeline, int group_index, binding_group const& group)
{
    CC_ASSERT(!in_rendering_scope(), "a scope is prepared before it opens");
    CC_ASSERT(group_index >= 0 && group_index < sg::max_binding_groups, "group index is out of range");

    // What declare_bound_groups declares of this one group at a draw, which raster_begin_rendering then flushes
    // before the render encoder opens.
    auto const& mtl_group = static_cast<metal_binding_group const&>(group);
    auto const stages = sg::pipeline_stage_flag::vertex | sg::pipeline_stage_flag::fragment;
    auto const* const footprint = &pipeline.footprint();
    for (auto const& bound : mtl_group.bound_buffers())
        if (auto const a = sg::access_at(footprint, group_index, bound.binding, bound.bound_as, stages); a.has_value())
            declare_buffer(bound.buffer, a.value().stages, a.value().access);
    for (auto const& bound : mtl_group.bound_textures())
        if (auto const a = sg::access_at(footprint, group_index, bound.binding, bound.bound_as, stages); a.has_value())
            declare_texture(bound.texture, a.value().stages, a.value().access);
    for (auto const& bound : mtl_group.bound_tlases())
        declare_traced(bound, stages);

    // The draw declares the pipeline's debug window too, which a reset copy may have written just before.
    if (sg::impl::debug_windows::k_enabled)
    {
        auto const window = _metal_context.debug_windows().window_for_recording(!footprint->debug_stages().is_empty());
        auto const writing = footprint->debug_stages();
        declare_buffer(window, writing.is_empty() ? stages : writing, sg::access_flag::shader_append);
    }
}

void metal_command_list::raster_prepare_buffer(raw_buffer_handle const& buffer,
                                               pipeline_stage_flags stages,
                                               access_flags access)
{
    CC_ASSERT(!in_rendering_scope(), "a scope is prepared before it opens");
    declare_buffer(buffer, stages, access);
}

void metal_command_list::clear_bound_groups()
{
    for (auto& bound_group : _bound_groups)
        bound_group = nullptr;
}

void metal_command_list::declare_raster_draw(bool indexed)
{
    place_inline_constants();

    // The bound groups, keyed to the two stages a draw runs in — the same policy compute_dispatch applies to its own.
    auto const graphics_stages = sg::pipeline_stage_flag::vertex | sg::pipeline_stage_flag::fragment;
    auto const* const footprint = _bound_raster != nullptr ? &_bound_raster->footprint() : nullptr;
    declare_bound_groups(graphics_stages, footprint);

    // The array bindings as the caller declared them, at the stages the code touches each in.
    declare_array_accesses(footprint, _bound_raster, graphics_stages, _raster_arrays);

    // The input assembler reads the bound vertex buffers, and an indexed draw fetches the index buffer too.
    for (auto const& vertex_buffer : _bound_vertex_buffers)
        if (vertex_buffer != nullptr)
            declare_buffer(vertex_buffer, sg::pipeline_stage_flag::vertex, sg::access_flag::vertex_read);
    if (indexed && _bound_index_buffer != nullptr)
        declare_buffer(_bound_index_buffer, sg::pipeline_stage_flag::vertex, sg::access_flag::index_read);

    flush_barriers();
    bind_software_trace();
}

void metal_command_list::raster_begin_rendering(rendering_info const& info)
{
    CC_ASSERT(!in_rendering_scope(), "a rendering scope is already open");

    // Declare and flush BEFORE the render encoder opens.
    //
    // A barrier *can* be emitted inside a render pass, but only with a vertex-stage source: `barrierAfterEncoderStages`
    // on a render encoder refuses `MTLStageFragment`, which is what `clamp_to_render_source` enforces.
    // The target transitions have no such source, so flushing them here is what keeps them out of that narrow form.
    // A dependency that does need a fragment source closes and reopens the pass instead, which costs every load op
    // being forced to LOAD — see `suspend_render_encoder`.
    for (auto const& target : info.color_targets)
        declare_texture(target.view.texture(), sg::pipeline_stage_flag::render_target, sg::access_flag::color_write);
    if (info.depth_stencil_target.has_value())
        declare_texture(info.depth_stencil_target.value().view.texture(), sg::pipeline_stage_flag::depth_stencil_target,
                        sg::access_flag::depth_write);
    flush_barriers();

    // The compute encoder has to close first: Metal allows one encoder open at a time.
    end_encoder();

    // **Whatever was bound for compute is not bound for this scope.** One set of per-slot bookkeeping serves all three
    // pipeline kinds here, where dx12 keeps a raster set of its own — so without this, a compute group bound before the
    // scope is still on the books at its first draw, declaring its resources and resolving its arrays.
    clear_bound_groups();

    _scope_info = info;
    open_render_encoder(false);
}

void metal_command_list::open_render_encoder(bool force_load)
{
    CC_ASSERT(!_native_scope_open, "sg recorded onto a list while a native scope is open; let the scope go first");

    auto const& info = _scope_info;

    auto const scope = autorelease_scope();
    auto* const descriptor = MTL4::RenderPassDescriptor::alloc()->init();

    // A reopened pass loads whatever the last one left, because the caller's clear or discard already happened when
    // the scope opened — honouring it again would wipe what the draws before the reopen produced.
    // Every encoder stores: `target_op` says what happens at the scope's start, and a discarded target keeps what it
    // draws, which a later reopen then loads.
    auto const load_of = [force_load](sg::target_op op) { return force_load ? MTL::LoadActionLoad : load_action_of(op); };

    auto width = 0;
    auto height = 0;

    for (auto i = isize(0); i < info.color_targets.size(); ++i)
    {
        auto const& target = info.color_targets[i];
        auto const& mtl_texture = static_cast<metal_texture const&>(*target.view.texture());
        auto* const attachment = descriptor->colorAttachments()->object(NS::UInteger(i));
        attachment->setTexture(mtl_texture.texture());
        attachment->setLevel(NS::UInteger(target.view.range().mip_range.start));
        attachment->setSlice(NS::UInteger(target.view.range().array_range.start));
        attachment->setLoadAction(load_of(target.op));
        attachment->setStoreAction(MTL::StoreActionStore);
        attachment->setClearColor(MTL::ClearColor(target.clear_color[0], target.clear_color[1], target.clear_color[2],
                                                  target.clear_color[3]));

        width = target.view.width();
        height = target.view.height();
    }

    if (info.depth_stencil_target.has_value())
    {
        auto const& target = info.depth_stencil_target.value();
        auto const& mtl_texture = static_cast<metal_texture const&>(*target.view.texture());

        auto* const attachment = descriptor->depthAttachment();
        attachment->setTexture(mtl_texture.texture());
        attachment->setLevel(NS::UInteger(target.view.range().mip_range.start));
        attachment->setSlice(NS::UInteger(target.view.range().array_range.start));
        attachment->setLoadAction(load_of(target.op));
        attachment->setStoreAction(MTL::StoreActionStore);
        attachment->setClearDepth(target.clear_depth);

        // A combined format is two attachments in Metal's model, where sg names one target.
        // Without the second, a stencil format gets no clear and every stencil test reads whatever was there.
        auto const format = target.view.texture()->description().format;
        if (sg::has_stencil(format))
        {
            auto* const stencil = descriptor->stencilAttachment();
            stencil->setTexture(mtl_texture.texture());
            stencil->setLevel(NS::UInteger(target.view.range().mip_range.start));
            stencil->setSlice(NS::UInteger(target.view.range().array_range.start));
            stencil->setLoadAction(load_of(target.op));
            stencil->setStoreAction(MTL::StoreActionStore);
            stencil->setClearStencil(target.clear_stencil);
        }

        width = width != 0 ? width : target.view.width();
        height = height != 0 ? height : target.view.height();
    }

    // A view over several layers of an array is a layered target, whose layer a vertex function's
    // `[[render_target_array_index]]` picks; Metal clamps that index to the length the pass states.
    auto const layers = !info.color_targets.empty() ? info.color_targets[0].view.range().array_range
                      : info.depth_stencil_target.has_value() ? info.depth_stencil_target.value().view.range().array_range
                                                              : cc::start_end{.start = 0, .end = 1};
    if (layers.end - layers.start > 1 || info.view_count > 1)
        descriptor->setRenderTargetArrayLength(
            NS::UInteger(cc::max(isize(layers.end - layers.start), isize(info.view_count))));
    // **Retained, because it outlives the pool this function opened.**
    // `renderCommandEncoder` hands back an autoreleased object, and the scope above drains when this returns — so an
    // unretained encoder is deallocated the moment `begin_rendering` exits, and `end_rendering` then messages freed
    // memory.
    // It cost a sanitizer run to see, because the freed object is usually still readable.
    _scope_depth_stencil_format = info.depth_stencil_target.has_value()
                                    ? info.depth_stencil_target.value().view.texture()->description().format
                                    : sg::pixel_format::undefined;

    _render_encoder = _buffer->renderCommandEncoder(descriptor)->retain();
    descriptor->release();
    CC_ASSERT(_render_encoder != nullptr, "metal refused a render command encoder");
    _draws_in_render_encoder = 0;
    _encoder_draw_commands = {};

    // Several views per draw: amplification `i` renders into layer `i` of every target, which the mapping adds to
    // the layer the vertex function writes, none, so that a stage need not write it.
    if (info.view_count > 1)
    {
        auto mappings = cc::vector<MTL::VertexAmplificationViewMapping>();
        for (auto view = 0; view < info.view_count; ++view)
            mappings.push_back({.viewportArrayIndexOffset = 0, .renderTargetArrayIndexOffset = u32(view)});
        _render_encoder->setVertexAmplificationCount(NS::UInteger(info.view_count), mappings.data());
    }

    // Every encoder is ordered against the queue on open, the same as the compute one.
    _render_encoder->barrierAfterQueueStages(MTL::StageAll, MTL::StageAll, MTL4::VisibilityOptionDevice);
    if (_wait_for_native_fence)
    {
        _render_encoder->waitForFence(_metal_context.native_scope_fence(), k_render_encoder_destination_stages);
        _wait_for_native_fence = false;
    }

    // Only a fresh scope takes its viewport and scissor from the info: a reopen finds the current ones already here,
    // which is what keeps a caller's mid-pass `set_viewport` across the boundary.
    if (!force_load)
    {
        auto const vp = info.viewport.has_value()
                          ? info.viewport.value()
                          : sg::viewport{.offset = tg::pos2f(0.0f, 0.0f), .size = tg::vec2f(float(width), float(height))};
        _scope_viewports[0]
            = MTL::Viewport{vp.offset[0], vp.offset[1], vp.size[0], vp.size[1], vp.min_depth, vp.max_depth};
        _scope_viewport_count = 1;

        _scope_size = tg::vec2i(width, height);
        _scope_scissors[0] = scissor_within(
            info.scissor.has_value() ? info.scissor.value() : tg::aabb2i(tg::pos2i(0, 0), tg::pos2i(width, height)),
            _scope_size);
        _scope_scissor_count = 1;
    }

    apply_scope_viewports();
    apply_scope_scissors();
}

void metal_command_list::apply_scope_viewports()
{
    if (_scope_viewport_count == 1)
        _render_encoder->setViewport(_scope_viewports[0]);
    else
        _render_encoder->setViewports(_scope_viewports, NS::UInteger(_scope_viewport_count));
}

void metal_command_list::apply_scope_scissors()
{
    if (_scope_scissor_count == 1)
        _render_encoder->setScissorRect(_scope_scissors[0]);
    else
        _render_encoder->setScissorRects(_scope_scissors, NS::UInteger(_scope_scissor_count));
}

void metal_command_list::suspend_render_encoder(cc::string_view cause, split_remedy remedy)
{
    if (_render_encoder == nullptr)
        return;

    // Publish what the pass has recorded so far, so the encoder opened next has a producer to wait on.
    // This is the same pair `raster_end_rendering` and `barrierAfterQueueStages` form at every other boundary.
    _render_encoder->barrierAfterStages(MTL::StageAll, MTL::StageAll, MTL4::VisibilityOptionDevice);
    _render_encoder->endEncoding();
    _render_encoder->release();
    _render_encoder = nullptr;
    _render_suspended = true;
    _render_split_cause = cause;
    _render_split_remedy = remedy;
}

void metal_command_list::resume_render_encoder()
{
    if (!_render_suspended)
        return;

    // The reopen is what the split costs, and what is counted: a scope whose last draw is behind it reopens nothing.
    ++_pass_reopens;
    note_render_pass_split(_render_split_cause, _render_split_remedy);

    // Whatever the copies recorded sits on the compute encoder, and only one encoder may be open.
    end_encoder();
    _render_suspended = false;
    open_render_encoder(true);

    // Encoder state does not survive the boundary, so everything the scope set is replayed onto the new encoder.
    // The bound groups do survive: their addresses live in the argument table, which is an object rather than
    // encoder state — rebinding the table is what brings them back.
    if (_bound_raster != nullptr)
    {
        _render_encoder->setRenderPipelineState(_bound_raster->state());
        if (_bound_raster->depth_stencil_state() != nullptr)
            _render_encoder->setDepthStencilState(_bound_raster->depth_stencil_state());

        auto const& raster = _bound_raster->rasterization();
        _render_encoder->setCullMode(cull_mode_of(raster.cull));
        _render_encoder->setTriangleFillMode(fill_mode_of(raster.fill));
        _render_encoder->setFrontFacingWinding(winding_of(raster.front));
        _render_encoder->setDepthBias(raster.depth_bias, raster.depth_bias_slope, raster.depth_bias_clamp);
        _render_encoder->setDepthClipMode(raster.depth_clip_enabled ? MTL::DepthClipModeClip : MTL::DepthClipModeClamp);

        _render_encoder->setArgumentTable(argument_table(), all_render_stages);
    }

    if (_scope_stencil_reference.has_value())
        _render_encoder->setStencilReferenceValue(_scope_stencil_reference.value());
    if (_scope_blend_constants.has_value())
    {
        auto const& c = _scope_blend_constants.value();
        _render_encoder->setBlendColor(c[0], c[1], c[2], c[3]);
    }
}

void metal_command_list::raster_end_rendering()
{
    CC_ASSERT(in_rendering_scope(), "no rendering scope is open");

    // Publish this pass to whatever is committed after it — the producer half of the queue barrier pair.
    // A suspended pass published when it closed, and nothing reopened it since.
    if (_render_encoder != nullptr)
    {
        _render_encoder->barrierAfterStages(MTL::StageAll, MTL::StageAll, MTL4::VisibilityOptionDevice);
        _render_encoder->endEncoding();
        _render_encoder->release();
        _render_encoder = nullptr;
    }
    _render_suspended = false;
    _bound_raster = nullptr;
    _bound_vertex_buffers.clear();
    _bound_vertex_addresses.clear();
    _bound_index_buffer = nullptr;
    _index_address = 0;
    _index_size_in_bytes = 0;
    _scope_depth_stencil_format = sg::pixel_format::undefined;
    _scope_info = {};
    _scope_stencil_reference = {};
    _scope_blend_constants = {};
    clear_bound_groups();

    // The core ended the values' half already; this is the list's.
    _raster_arrays.end_all();
}

void metal_command_list::raster_bind_pipeline(raster_pipeline const& pipeline)
{
    CC_ASSERT(in_rendering_scope(), "binding a raster pipeline needs an open rendering scope");

    auto const& mtl_pipeline = static_cast<metal_raster_pipeline const&>(pipeline);

    // The one thing `depth_stencil_format` is carried for: MTL4 builds the pipeline without it, so a pipeline drawn
    // into a scope whose depth target is a different format is not an error anywhere below this.
    CC_ASSERT(mtl_pipeline.depth_stencil_format() == _scope_depth_stencil_format,
              "this pipeline's depth_stencil_format is not the rendering scope's depth-stencil target format");

    _bound_raster = &mtl_pipeline;
    rebind_inline_constants(static_cast<metal_pipeline_layout const*>(mtl_pipeline.layout().get()));
    bind_layout_samplers(static_cast<metal_pipeline_layout const*>(mtl_pipeline.layout().get()));
    _bound_layout = static_cast<metal_pipeline_layout const*>(mtl_pipeline.layout().get());
    bind_debug_window(mtl_pipeline.footprint());

    // A suspended scope's resume replays all of the below from `_bound_raster`.
    if (_render_encoder == nullptr)
        return;

    _render_encoder->setRenderPipelineState(mtl_pipeline.state());
    if (mtl_pipeline.depth_stencil_state() != nullptr)
        _render_encoder->setDepthStencilState(mtl_pipeline.depth_stencil_state());

    // Cull, fill, winding and depth bias are encoder state here rather than pipeline state, so they are replayed on
    // every bind — which is what keeps them consistent with the pipeline a caller believes is bound.
    auto const& raster = mtl_pipeline.rasterization();
    _render_encoder->setCullMode(cull_mode_of(raster.cull));
    _render_encoder->setTriangleFillMode(fill_mode_of(raster.fill));
    _render_encoder->setFrontFacingWinding(winding_of(raster.front));
    _render_encoder->setDepthBias(raster.depth_bias, raster.depth_bias_slope, raster.depth_bias_clamp);
    _render_encoder->setDepthClipMode(raster.depth_clip_enabled ? MTL::DepthClipModeClip : MTL::DepthClipModeClamp);

    _render_encoder->setArgumentTable(argument_table(), all_render_stages);
}

void metal_command_list::raster_bind_group(int group_index, binding_group const& group)
{
    CC_ASSERT(in_rendering_scope(), "binding a group needs an open rendering scope");
    bind_group_to_table(group_index, group);
}

void metal_command_list::raster_set_viewport(viewport const& vp)
{
    CC_ASSERT(in_rendering_scope(), "setting the viewport needs an open rendering scope");
    raster_set_viewports(cc::span<viewport const>(&vp, 1));
}

void metal_command_list::raster_set_scissor(tg::aabb2i const& rect)
{
    raster_set_scissors(cc::span<tg::aabb2i const>(&rect, 1));
}

void metal_command_list::raster_set_viewports(cc::span<viewport const> viewports)
{
    CC_ASSERT(in_rendering_scope(), "setting the viewport needs an open rendering scope");
    CC_ASSERT(!viewports.empty() && viewports.size() <= sg::max_viewports, "set_viewports takes 1 to max_viewports "
                                                                           "viewports");
    for (auto i = isize(0); i < viewports.size(); ++i)
    {
        auto const& vp = viewports[i];
        _scope_viewports[i]
            = MTL::Viewport{vp.offset[0], vp.offset[1], vp.size[0], vp.size[1], vp.min_depth, vp.max_depth};
    }
    _scope_viewport_count = viewports.size();

    // Several viewports take a scissor each, which Metal requires to match their count; each starts as its viewport.
    if (viewports.size() > 1)
    {
        for (auto i = isize(0); i < viewports.size(); ++i)
        {
            auto const& vp = viewports[i];
            _scope_scissors[i]
                = scissor_within(tg::aabb2i(tg::pos2i(int(vp.offset[0]), int(vp.offset[1])),
                                            tg::pos2i(int(vp.offset[0] + vp.size[0]), int(vp.offset[1] + vp.size[1]))),
                                 _scope_size);
        }
        _scope_scissor_count = viewports.size();
    }
    else if (_scope_scissor_count > 1)
    {
        _scope_scissors[0]
            = scissor_within(tg::aabb2i(tg::pos2i(0, 0), tg::pos2i(_scope_size[0], _scope_size[1])), _scope_size);
        _scope_scissor_count = 1;
    }

    if (_render_encoder != nullptr)
    {
        apply_scope_viewports();
        apply_scope_scissors();
    }
}

void metal_command_list::raster_set_scissors(cc::span<tg::aabb2i const> rects)
{
    CC_ASSERT(in_rendering_scope(), "setting the scissor needs an open rendering scope");
    CC_ASSERT(!rects.empty() && rects.size() <= sg::max_viewports, "set_scissors takes 1 to max_viewports rects");
    for (auto i = isize(0); i < rects.size(); ++i)
        _scope_scissors[i] = scissor_within(rects[i], _scope_size);
    _scope_scissor_count = rects.size();
    if (_render_encoder != nullptr)
        apply_scope_scissors();
}

void metal_command_list::raster_set_stencil_reference(u32 reference)
{
    CC_ASSERT(in_rendering_scope(), "setting the stencil reference needs an open rendering scope");
    _scope_stencil_reference = reference;
    if (_render_encoder != nullptr)
        _render_encoder->setStencilReferenceValue(reference);
}

void metal_command_list::raster_set_blend_constants(tg::vec4f constants)
{
    CC_ASSERT(in_rendering_scope(), "setting the blend constants needs an open rendering scope");
    _scope_blend_constants = constants;
    if (_render_encoder != nullptr)
        _render_encoder->setBlendColor(constants[0], constants[1], constants[2], constants[3]);
}

void metal_command_list::raster_draw(draw_config const& config)
{
    CC_ASSERT(in_rendering_scope(), "a draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr, "a draw needs a bound raster pipeline");

    if (config.vertex_range.size == 0 || config.instance_range.size == 0)
        return;

    declare_raster_draw(false);
    resume_render_encoder();

    _render_encoder->drawPrimitives(primitive_type_of(_bound_raster->topology()),
                                    NS::UInteger(config.vertex_range.offset), NS::UInteger(config.vertex_range.size),
                                    NS::UInteger(config.instance_range.size), NS::UInteger(config.instance_range.offset));
    ++_draws_in_render_encoder;
}

void metal_command_list::raster_draw_mesh_tasks(int x, int y, int z)
{
    CC_ASSERT(in_rendering_scope(), "a mesh draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr && _bound_raster->is_mesh(), "a mesh draw needs a bound mesh pipeline");
    if (x == 0 || y == 0 || z == 0)
        return;

    declare_raster_draw(false);
    resume_render_encoder();
    // the workgroups of the first stage: the object stage's where it has one, the mesh stage's otherwise
    _render_encoder->drawMeshThreadgroups(MTL::Size(NS::UInteger(x), NS::UInteger(y), NS::UInteger(z)),
                                          _bound_raster->object_threads(), _bound_raster->mesh_threads());
    ++_draws_in_render_encoder;
}

void metal_command_list::raster_draw_mesh_tasks_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count)
{
    CC_ASSERT(in_rendering_scope(), "an indirect mesh draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr && _bound_raster->is_mesh(), "a mesh draw needs a bound mesh pipeline");
    static_assert(sizeof(sg::dispatch_args) == sizeof(MTL::DispatchThreadgroupsIndirectArguments));

    declare_buffer(args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_raster_draw(false);
    resume_render_encoder();

    // MTL4 draws one record per call, each a grid of workgroups as a dispatch's is
    auto const& mtl_buffer = static_cast<metal_buffer const&>(*args);
    auto const stride = u64(sizeof(sg::dispatch_args));
    for (auto i = isize(0); i < count; ++i)
    {
        _render_encoder->drawMeshThreadgroups(
            MTL::GPUAddress(mtl_buffer.gpu_address() + u64(offset_in_bytes) + u64(i) * stride),
            _bound_raster->object_threads(), _bound_raster->mesh_threads());
        ++_draws_in_render_encoder;
    }
}

void metal_command_list::raster_draw_geometry_polyfilled(sg::impl::mesh_polyfill_state const& polyfill,
                                                         sg::impl::geometry_polyfill_draw const& draw)
{
    CC_ASSERT(in_rendering_scope(), "a draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr, "a draw needs a bound raster pipeline");
    CC_ASSERT(!draw.is_indexed || _bound_index_buffer != nullptr, "an indexed draw needs a bound index buffer");
    auto const* const compute = dynamic_cast<metal_compute_pipeline const*>(polyfill.compute.get());
    CC_ASSERT(compute != nullptr, "a geometry polyfill's compute half is not a metal compute_pipeline");
    constexpr auto streams = cc::span<sg::reserved_binding_address const>(sg::reserved_geometry_vertices).size();
    CC_ASSERTF(_bound_vertex_buffers.size() <= streams,
               "a polyfilled geometry stage reads at most {} vertex buffers, and {} are bound", streams,
               _bound_vertex_buffers.size());

    // One thread a primitive of an instance, each owning its slots of a buffer of the draw's own.
    auto const threads = u64(draw.primitives) * u64(draw.instances);
    auto const scratch = _metal_context.transient.create_raw_buffer(isize(threads * u64(polyfill.words_per_group) * 4),
                                                                    sg::buffer_usage::readwrite_buffer);
    auto const& mtl_scratch = static_cast<metal_buffer const&>(*scratch);

    // What the compute half reads of the draw: the buffers' offsets are folded into the addresses bound below.
    u32 const values[12] = {draw.first,
                            draw.primitives,
                            draw.is_indexed ? (_index_format == sg::index_format::uint16 ? 1u : 2u) : 0u,
                            u32(draw.vertex_offset),
                            draw.first_instance,
                            0,
                            0,
                            draw.is_strip ? u32(polyfill.input_corners) : 0u, // [1].w: a strip's corners, 0 for a list
                            0,
                            0,
                            0,
                            0};
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(values)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "a polyfilled geometry stage's draw could not be staged: the metal device "
                                             "refused a one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), values, sizeof(values));

    // The compute half runs outside the pass, which Metal has no dispatch inside of: the draw splits the scope.
    suspend_render_encoder("a polyfilled geometry stage", split_remedy::none);
    bind_geometry_strip(draw, staging.buffer->gpuAddress() + u64(staging.offset), sg::pipeline_stage_flag::compute);
    place_inline_constants();
    declare_bound_groups(sg::pipeline_stage_flag::compute, &compute->footprint());
    for (auto const& vertex_buffer : _bound_vertex_buffers)
        if (vertex_buffer != nullptr)
            declare_buffer(vertex_buffer, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    if (draw.is_indexed)
        declare_buffer(_bound_index_buffer, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    declare_buffer(scratch, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    bind_debug_window(compute->footprint());

    // Metal's validation wants every buffer the kernel declares bound, read or not: a slot the draw has no buffer for
    // takes the draw's own values, which the kernel never reads there.
    auto* const table = argument_table();
    auto const draw_address = staging.buffer->gpuAddress() + u64(staging.offset);
    table->setAddress(mtl_scratch.gpu_address(), NS::UInteger(sg::reserved_mesh_output.metal_buffer));
    table->setAddress(draw_address, NS::UInteger(sg::reserved_geometry_draw.metal_buffer));
    table->setAddress(draw.is_indexed ? _index_address : draw_address,
                      NS::UInteger(sg::reserved_geometry_indices.metal_buffer));
    for (auto i = isize(0); i < isize(streams); ++i)
    {
        auto const address = i < _bound_vertex_addresses.size() ? _bound_vertex_addresses[i] : u64(0);
        table->setAddress(address != 0 ? address : draw_address,
                          NS::UInteger(sg::reserved_geometry_vertices[i].metal_buffer));
    }

    auto* const encoder = compute_encoder();
    encoder->setComputePipelineState(compute->state());
    encoder->setArgumentTable(table);
    auto const size = compute->workgroup_size();
    encoder->dispatchThreads(MTL::Size(NS::UInteger(threads), 1, 1),
                             MTL::Size(NS::UInteger(size.x), NS::UInteger(size.y), NS::UInteger(size.z)));
    // the encoder's pipeline is the polyfill's now, which the next dispatch of the bound compute pipeline sets again
    if (_bound_compute != nullptr)
        encoder->setComputePipelineState(_bound_compute->state());

    // The vertex half draws every corner of every slot, in order, under the raster state as it was.
    table->setAddress(mtl_scratch.gpu_address(), NS::UInteger(sg::reserved_mesh_input.metal_buffer));
    declare_buffer(scratch, sg::pipeline_stage_flag::vertex, sg::access_flag::shader_read);
    bind_debug_window(_bound_raster->footprint());
    declare_raster_draw(false);
    resume_render_encoder();
    auto const corners = u64(polyfill.primitives_per_group) * u64(polyfill.corners);
    _render_encoder->drawPrimitives(primitive_type_of(_bound_raster->topology()), NS::UInteger(0),
                                    NS::UInteger(threads * corners), NS::UInteger(1), NS::UInteger(0));
    ++_draws_in_render_encoder;
}

void metal_command_list::raster_draw_geometry_meshed(sg::impl::geometry_polyfill_draw const& draw)
{
    CC_ASSERT(in_rendering_scope(), "a draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr && _bound_raster->is_mesh(), "a geometry mesh route draws a mesh pipeline");
    CC_ASSERT(!draw.is_indexed || _bound_index_buffer != nullptr, "an indexed draw needs a bound index buffer");
    constexpr auto streams = cc::span<sg::reserved_binding_address const>(sg::reserved_geometry_vertices).size();
    CC_ASSERTF(_bound_vertex_buffers.size() <= streams,
               "a geometry mesh route reads at most {} vertex buffers, and {} are bound", streams,
               _bound_vertex_buffers.size());

    // What the mesh stage reads of the draw, as the compute route's half does, and the instances its lanes stop at.
    u32 const values[12] = {draw.first,
                            draw.primitives,
                            draw.is_indexed ? (_index_format == sg::index_format::uint16 ? 1u : 2u) : 0u,
                            u32(draw.vertex_offset),
                            draw.first_instance,
                            0,
                            draw.instances,
                            draw.is_strip ? u32(_bound_raster->geometry_mesh_corners()) : 0u, // [1].w: a strip's corners
                            0,
                            0,
                            0,
                            0};
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(values)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "a geometry mesh route's draw could not be staged: the metal device "
                                             "refused a one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), values, sizeof(values));

    // An indexed strip's scan runs outside the pass first, which splits it for that draw alone.
    bind_geometry_strip(draw, staging.buffer->gpuAddress() + u64(staging.offset), sg::pipeline_stage_flag::vertex);

    // The draw's buffers are the mesh stage's to read, inside the pass: nothing else splits it.
    for (auto const& vertex_buffer : _bound_vertex_buffers)
        if (vertex_buffer != nullptr)
            declare_buffer(vertex_buffer, sg::pipeline_stage_flag::vertex, sg::access_flag::shader_read);
    if (draw.is_indexed)
        declare_buffer(_bound_index_buffer, sg::pipeline_stage_flag::vertex, sg::access_flag::shader_read);
    auto* const table = argument_table();
    auto const draw_address = staging.buffer->gpuAddress() + u64(staging.offset);
    table->setAddress(draw_address, NS::UInteger(sg::reserved_geometry_draw.metal_buffer));
    table->setAddress(draw.is_indexed ? _index_address : draw_address,
                      NS::UInteger(sg::reserved_geometry_indices.metal_buffer));
    for (auto i = isize(0); i < isize(streams); ++i)
    {
        auto const address = i < _bound_vertex_addresses.size() ? _bound_vertex_addresses[i] : u64(0);
        table->setAddress(address != 0 ? address : draw_address,
                          NS::UInteger(sg::reserved_geometry_vertices[i].metal_buffer));
    }

    declare_raster_draw(false);
    resume_render_encoder();
    auto const lanes = u64(_bound_raster->mesh_threads().width);
    auto const groups = (u64(draw.primitives) * u64(draw.instances) + lanes - 1) / lanes;
    _render_encoder->drawMeshThreadgroups(MTL::Size(NS::UInteger(groups), 1, 1), _bound_raster->object_threads(),
                                          _bound_raster->mesh_threads());
    ++_draws_in_render_encoder;
}

void metal_command_list::bind_geometry_strip(sg::impl::geometry_polyfill_draw const& draw,
                                             u64 draw_address,
                                             sg::pipeline_stage_flag reader)
{
    auto* const table = argument_table();
    auto const& scan_handle = _bound_raster->geometry_strip_scan();
    if (!draw.is_strip || !draw.is_indexed || scan_handle == nullptr)
    {
        table->setAddress(draw_address, NS::UInteger(sg::reserved_geometry_strip.metal_buffer));
        return;
    }
    auto const* const scan = dynamic_cast<metal_compute_pipeline const*>(scan_handle.get());
    CC_ASSERT(scan != nullptr, "a geometry polyfill's strip scan is not a metal compute_pipeline");

    // One word a window, the windows being the same for every instance.
    auto const windows = _metal_context.transient.create_raw_buffer(isize(cc::max(draw.primitives, 1u)) * 4,
                                                                    sg::buffer_usage::readwrite_buffer);
    auto const& mtl_windows = static_cast<metal_buffer const&>(*windows);
    suspend_render_encoder("a polyfilled geometry stage's strip scan", split_remedy::none);
    declare_buffer(_bound_index_buffer, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    declare_buffer(windows, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    bind_debug_window(scan->footprint());
    table->setAddress(draw_address, NS::UInteger(sg::reserved_geometry_draw.metal_buffer));
    table->setAddress(_index_address, NS::UInteger(sg::reserved_geometry_indices.metal_buffer));
    table->setAddress(mtl_windows.gpu_address(), NS::UInteger(sg::reserved_geometry_strip.metal_buffer));
    auto* const encoder = compute_encoder();
    encoder->setComputePipelineState(scan->state());
    encoder->setArgumentTable(table);
    // one workgroup, which walks every window
    auto const size = scan->workgroup_size();
    encoder->dispatchThreads(MTL::Size(NS::UInteger(size.x), 1, 1),
                             MTL::Size(NS::UInteger(size.x), NS::UInteger(size.y), NS::UInteger(size.z)));
    if (_bound_compute != nullptr)
        encoder->setComputePipelineState(_bound_compute->state());
    // the stage reads what the scan wrote, after it
    declare_buffer(windows, reader, sg::access_flag::shader_read);
}

void metal_command_list::raster_draw_tessellation_polyfilled(sg::impl::tessellation_polyfill_state const& polyfill,
                                                             sg::impl::geometry_polyfill_draw const& draw)
{
    CC_ASSERT(in_rendering_scope(), "a draw needs an open rendering scope");
    CC_ASSERT(_bound_raster != nullptr, "a draw needs a bound raster pipeline");
    CC_ASSERT(!draw.is_indexed || _bound_index_buffer != nullptr, "an indexed draw needs a bound index buffer");
    auto const pass = [](sg::compute_pipeline_handle const& handle)
    {
        auto const* const p = dynamic_cast<metal_compute_pipeline const*>(handle.get());
        CC_ASSERT(p != nullptr, "a tessellation polyfill's pass is not a metal compute_pipeline");
        return p;
    };
    auto const* const control = pass(polyfill.control);
    auto const* const count = pass(polyfill.count);
    auto const* const scan = pass(polyfill.scan);
    auto const* const generate = pass(polyfill.generate);
    auto const* const evaluation = pass(polyfill.evaluation);
    constexpr auto streams = cc::span<sg::reserved_binding_address const>(sg::reserved_geometry_vertices).size();
    CC_ASSERTF(_bound_vertex_buffers.size() <= streams,
               "polyfilled tessellation reads at most {} vertex buffers, and {} are bound", streams,
               _bound_vertex_buffers.size());

    // A patch of every instance owns its words of each buffer of the draw's own, sized for the largest factor.
    auto const patches = u64(draw.primitives) * u64(draw.instances);
    auto const points = patches * u64(polyfill.max_points());
    auto const make
        = [&](u64 words, auto usage) { return _metal_context.transient.create_raw_buffer(isize(words * 4), usage); };
    auto const rw = sg::buffer_usage::readwrite_buffer;
    auto const controls = make(patches * u64(polyfill.patch_words), rw);
    auto const records = make(patches * 8, rw);
    auto const point_words = make(points * 3, rw);
    auto const indices = make(patches * u64(polyfill.max_indices()), rw);
    auto const args = make(16, rw | sg::buffer_usage::indirect_command_buffer);
    auto const vertices = make(points * u64(polyfill.vertex_words), rw);
    auto const address
        = [](sg::raw_buffer_handle const& b) { return static_cast<metal_buffer const&>(*b).gpu_address(); };

    // What the passes read of the draw: the geometry polyfill's three rows, then the tessellation's two.
    u32 const values[20] = {draw.first,
                            draw.primitives,
                            draw.is_indexed ? (_index_format == sg::index_format::uint16 ? 1u : 2u) : 0u,
                            u32(draw.vertex_offset),
                            draw.first_instance,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            0,
                            draw.primitives,
                            draw.instances,
                            u32(polyfill.partitioning),
                            u32(polyfill.output),
                            u32(polyfill.domain),
                            u32(polyfill.control_points),
                            u32(polyfill.patch_words),
                            cc::bit_cast<u32>(polyfill.max_factor)};
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(values)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "a polyfilled tessellation's draw could not be staged: the metal device "
                                             "refused a one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), values, sizeof(values));

    // The passes run outside the pass, which Metal has no dispatch inside of: the draw splits the scope.
    suspend_render_encoder("polyfilled tessellation", split_remedy::none);
    place_inline_constants();
    declare_bound_groups(sg::pipeline_stage_flag::compute, &control->footprint());
    for (auto const& vertex_buffer : _bound_vertex_buffers)
        if (vertex_buffer != nullptr)
            declare_buffer(vertex_buffer, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    if (draw.is_indexed)
        declare_buffer(_bound_index_buffer, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    for (auto const* const written : {&controls, &records})
        declare_buffer(*written, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    bind_debug_window(control->footprint());

    // Metal's validation wants every buffer a kernel declares bound, read or not: a slot the draw has no buffer for
    // takes the draw's own values, which no pass reads there.
    auto* const table = argument_table();
    auto const draw_address = staging.buffer->gpuAddress() + u64(staging.offset);
    table->setAddress(address(vertices), NS::UInteger(sg::reserved_mesh_output.metal_buffer));
    table->setAddress(draw_address, NS::UInteger(sg::reserved_geometry_draw.metal_buffer));
    table->setAddress(draw.is_indexed ? _index_address : draw_address,
                      NS::UInteger(sg::reserved_geometry_indices.metal_buffer));
    for (auto i = isize(0); i < isize(streams); ++i)
    {
        auto const a = i < _bound_vertex_addresses.size() ? _bound_vertex_addresses[i] : u64(0);
        table->setAddress(a != 0 ? a : draw_address, NS::UInteger(sg::reserved_geometry_vertices[i].metal_buffer));
    }
    table->setAddress(draw_address + 12 * 4, NS::UInteger(sg::reserved_tessellation_draw.metal_buffer));
    table->setAddress(address(records), NS::UInteger(sg::reserved_tessellation_patches.metal_buffer));
    table->setAddress(address(controls), NS::UInteger(sg::reserved_tessellation_controls.metal_buffer));
    table->setAddress(address(point_words), NS::UInteger(sg::reserved_tessellation_points.metal_buffer));
    table->setAddress(address(indices), NS::UInteger(sg::reserved_tessellation_indices.metal_buffer));
    table->setAddress(address(args), NS::UInteger(sg::reserved_tessellation_args.metal_buffer));

    auto* const encoder = compute_encoder();
    encoder->setArgumentTable(table);
    // each pass takes the debug window as its own footprint asks, since any of them may print or assert
    auto const run = [&](metal_compute_pipeline const* p, u64 threads)
    {
        bind_debug_window(p->footprint());
        auto const size = p->workgroup_size();
        encoder->setComputePipelineState(p->state());
        encoder->dispatchThreads(MTL::Size(NS::UInteger(threads), 1, 1),
                                 MTL::Size(NS::UInteger(size.x), NS::UInteger(size.y), NS::UInteger(size.z)));
    };
    // each pass reads what the one before it wrote
    run(control, patches);
    declare_buffer(records, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    run(count, patches);
    declare_buffer(records, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    declare_buffer(args, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    run(scan, scan->workgroup_size().x); // one workgroup, which walks every patch
    declare_buffer(records, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    declare_buffer(point_words, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    declare_buffer(indices, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    run(generate, patches);
    // the evaluation pass is as many workgroups as the scan counted, the arguments it wrote after the draw's
    declare_buffer(args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    declare_buffer(point_words, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    declare_buffer(controls, sg::pipeline_stage_flag::compute, sg::access_flag::shader_read);
    declare_buffer(vertices, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();
    {
        bind_debug_window(evaluation->footprint());
        auto const size = evaluation->workgroup_size();
        encoder->setComputePipelineState(evaluation->state());
        encoder->dispatchThreadgroups(MTL::GPUAddress(address(args) + 5 * 4),
                                      MTL::Size(NS::UInteger(size.x), NS::UInteger(size.y), NS::UInteger(size.z)));
    }
    // the encoder's pipeline is the polyfill's now, which the next dispatch of the bound compute pipeline sets again
    if (_bound_compute != nullptr)
        encoder->setComputePipelineState(_bound_compute->state());

    // The vertex half draws the points by the tessellator's indices, under the raster state as it was.
    table->setAddress(address(vertices), NS::UInteger(sg::reserved_mesh_input.metal_buffer));
    declare_buffer(vertices, sg::pipeline_stage_flag::vertex, sg::access_flag::shader_read);
    declare_buffer(indices, sg::pipeline_stage_flag::vertex, sg::access_flag::shader_read);
    declare_buffer(args, sg::pipeline_stage_flag::draw_indirect, sg::access_flag::indirect_read);
    bind_debug_window(_bound_raster->footprint());
    declare_raster_draw(false);
    resume_render_encoder();
    _render_encoder->drawIndexedPrimitives(
        primitive_type_of(_bound_raster->topology()), MTL::IndexTypeUInt32, MTL::GPUAddress(address(indices)),
        NS::UInteger(patches * u64(polyfill.max_indices()) * 4), MTL::GPUAddress(address(args)));
    ++_draws_in_render_encoder;
}

void metal_command_list::raytracing_bind_pipeline(raytracing_pipeline const& pipeline)
{
    // Nothing is bound to an encoder here: which compute pipeline state runs is decided by the raygen shader the
    // dispatch names, and the table is what resolves it.
    // So this only records the pipeline a later dispatch_rays must have been built for.
    _bound_raytracing = static_cast<metal_raytracing_pipeline const*>(&pipeline);
    rebind_inline_constants(static_cast<metal_pipeline_layout const*>(_bound_raytracing->layout().get()));
    bind_layout_samplers(static_cast<metal_pipeline_layout const*>(_bound_raytracing->layout().get()));
    _bound_layout = static_cast<metal_pipeline_layout const*>(_bound_raytracing->layout().get());
    // the raygen takes the debug window and hands it every stage it calls (EMIT-183)
    bind_debug_window(_bound_raytracing->footprint());
}

void metal_command_list::raytracing_bind_group(int group_index, binding_group const& group)
{
    CC_ASSERT(_bound_raytracing != nullptr, "bind a raytracing pipeline before binding its groups");
    bind_group_to_table(group_index, group);
}

void metal_command_list::raytracing_dispatch_rays(raytracing_shader_table const& table,
                                                  raygen_index raygen,
                                                  int width,
                                                  int height,
                                                  int depth)
{
    CC_ASSERT(_bound_raytracing != nullptr, "no raytracing pipeline is bound");
    CC_ASSERT(width >= 1 && height >= 1 && depth >= 1, "each dispatch_rays dimension must be >= 1");

    auto const& mtl_table = static_cast<metal_raytracing_shader_table const&>(table);
    CC_ASSERT(mtl_table.pipeline().get() == static_cast<sg::raytracing_pipeline const*>(_bound_raytracing),
              "this shader table was built for a different raytracing pipeline than the one bound");

    auto const& binding = mtl_table.binding_for(raygen);

    // The same declare-then-flush rhythm a dispatch uses, at the raytracing stage — a bound TLAS surfaces as
    // accel_read through the group's own declare.
    place_inline_constants();
    declare_bound_groups(sg::pipeline_stage_flag::raytracing, &_bound_raytracing->footprint());
    declare_array_accesses(&_bound_raytracing->footprint(), _bound_raytracing, sg::pipeline_stage_flag::raytracing,
                           _compute_arrays);
    // A kernel reads the hit-group offsets of whichever bound TLAS it traced.
    for (auto const* const bound_group : _bound_groups)
        if (bound_group != nullptr)
            for (auto const& bound : bound_group->bound_tlases())
                if (auto const& offsets = static_cast<metal_tlas const&>(*bound).hit_group_offsets(); offsets != nullptr)
                    declare_buffer(offsets, sg::pipeline_stage_flag::raytracing, sg::access_flag::storage_read);
    flush_barriers();

    auto* const encoder = compute_encoder();
    encoder->setComputePipelineState(binding.state);
    encoder->setArgumentTable(argument_table());

    // The four function tables reach the kernel as the reserved group's argument buffer, above every group a caller
    // may bind — see sg::reserved_binding_group.
    argument_table()->setAddress(MTL::GPUAddress(binding.arguments->gpuAddress()),
                                 NS::UInteger(sg::reserved_binding_group));

    // Each bound group's hit-offsets mirror, which a kernel finds a closest hit's record through, staged per dispatch
    // since the groups bound may change between two.
    // The slot is always bound, because the kernel declares it whether this dispatch traces or not: an unbound slot
    // would hand it the previous dispatch's address.
    u64 mirrors[sg::max_binding_groups] = {};
    for (auto g = 0; g < sg::max_binding_groups; ++g)
        if (_bound_groups[g] != nullptr)
            mirrors[g] = _bound_groups[g]->hit_offsets_address();
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(mirrors)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "dispatch_rays could not stage its hit offsets: the metal device refused "
                                             "a one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), mirrors, sizeof(mirrors));
    argument_table()->setAddress(staging.buffer->gpuAddress() + u64(staging.offset),
                                 NS::UInteger(k_hit_group_offsets_buffer_index));

    // A raygen kernel is dispatched by thread count rather than by threadgroup: sg's width/height/depth is a ray grid,
    // and Metal takes the threadgroup shape separately.
    // sg carries none on this call, so it comes from the pipeline — clamped per axis to the grid, because Metal
    // rejects a threadgroup larger than the grid in any dimension rather than trimming it.
    auto const max_threads = isize(binding.state->maxTotalThreadsPerThreadgroup());
    auto const group_x = cc::min(isize(width), cc::max(isize(1), isize(binding.state->threadExecutionWidth())));
    auto const group_y = cc::min(isize(height), cc::max(isize(1), max_threads / group_x));
    auto const group_z = cc::min(isize(depth), cc::max(isize(1), max_threads / (group_x * group_y)));

    encoder->dispatchThreads(MTL::Size(NS::UInteger(width), NS::UInteger(height), NS::UInteger(depth)),
                             MTL::Size(NS::UInteger(group_x), NS::UInteger(group_y), NS::UInteger(group_z)));
}

bool metal_command_list::query_timestamps_supported() const
{
    return _metal_context.queries().supports_timestamps();
}

sg::gpu_timestamp metal_command_list::query_record_gpu_timestamp()
{
    auto& queries = _metal_context.queries();

    // Callable rather than fatal, which is the contract for an unsupported backend: the caller gets an invalid query
    // that never becomes ready, and code written against a backend that has timestamps still runs here.
    // A stub would abort instead — and in a release build, where CC_ASSERT is off, take the process with it.
    if (!queries.supports_timestamps())
        return {};

    auto const needs_fresh = _active_timestamp_lease < 0
                          || _leased_counter_heaps[_active_timestamp_lease]->next_slot
                                 >= _leased_counter_heaps[_active_timestamp_lease]->slot_count;
    if (needs_fresh)
    {
        auto lease = queries.acquire_lease();
        if (lease == nullptr)
            return {}; // the device refused a heap, which it reported; the caller sees an invalid query, as when unsupported
        _active_timestamp_lease = int(_leased_counter_heaps.size());
        _leased_counter_heaps.push_back(cc::move(lease));
    }

    auto& lease = *_leased_counter_heaps[_active_timestamp_lease];
    auto const slot = lease.next_slot++;

    // **A timestamp is written at command-buffer level, not into an encoder**, so the open one has to close first.
    // That is also what makes the value meaningful: it is written once everything recorded before it has completed,
    // which is what makes the difference between two of them the duration of the work between.
    end_encoder();
    _buffer->writeTimestampIntoHeap(lease.heap, NS::UInteger(lease.first_slot + slot));

    return sg::gpu_timestamp(std::shared_ptr<sg::data_future<u64> const>(lease.shared_future), isize(slot),
                             queries.timestamp_tick_to_seconds());
}

void metal_command_list::finalize_queries_before_close()
{
    // Ranges are leased on demand, so every leased range holds at least one recorded timestamp.
    for (auto& lease : _leased_counter_heaps)
    {
        CC_ASSERT(lease->next_slot > 0, "leased a counter heap range and recorded nothing into it");
        auto const size_in_bytes = isize(lease->next_slot) * isize(sizeof(u64));

        auto const staging = _metal_context.download_ring().reserve(size_in_bytes);
        if (!staging.is_valid())
        {
            _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused "
                                                                                         "timestamp readback staging");
            continue; // the handles keep their invalid future, which reads as never ready
        }
        adopt_overflow_staging(staging);

        // Straight into the staging ring, where vulkan needs a transient buffer in between: a resolve names a GPU
        // address rather than a bound resource, so the ring's own buffer is as good a destination as any.
        // No fences: the resolve is ordered by the command buffer it sits in, like every other call here.
        _buffer->resolveCounterHeap(
            lease->heap, NS::Range(NS::UInteger(lease->first_slot), NS::UInteger(lease->next_slot)),
            MTL4::BufferRange(staging.buffer->gpuAddress() + u64(staging.offset), u64(size_in_bytes)), nullptr, nullptr);

        auto destination = cc::pinned_data<byte>::create_uninitialized(size_in_bytes);
        auto completion = cc::make_async_manual<cc::unit>();

        _pending_downloads.push_back({.copy_out =
                                          [staging, destination, size_in_bytes, completion]() mutable
                                      {
                                          cc::memcpy(destination.data(), staging.bytes().data(), size_t(size_in_bytes));
                                          completion->push_value(cc::unit{});
                                      },
                                      .completion = completion,
                                      .staging_retained = retain_download_staging(staging),
                                      .ring_copy = account_download_staging(staging)});

        // Assigned in place, so the handles already handed out see it.
        *lease->shared_future = sg::data_future<u64>(
            sg::bytes_future(cc::pinned_data<byte const>(cc::move(destination)), cc::move(completion)));
    }

    // Back through the epoch rather than straight away: the resolve just recorded still names each range, right up
    // until this epoch's work has finished.
    for (auto& lease : _leased_counter_heaps)
        _metal_context.epochs().defer([system = &_metal_context.queries(), held = cc::move(lease)]() mutable
                                      { system->release_lease(cc::move(held)); });
    _leased_counter_heaps.clear();
    _active_timestamp_lease = -1;
}

void metal_command_list::release_queries_on_drop()
{
    // Straight back rather than through the epoch: nothing was committed, so no pending command names them.
    for (auto& lease : _leased_counter_heaps)
        _metal_context.queries().release_lease(cc::move(lease));
    _leased_counter_heaps.clear();
    _active_timestamp_lease = -1;
}
} // namespace sg::backend::metal

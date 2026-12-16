#include "metal_transfer.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/record/log.hh>
#include <clean-core/thread/thread.hh>
#include <shaped-graphics/backends/metal/metal_barrier.hh>
#include <shaped-graphics/backends/metal/metal_buffer.hh>
#include <shaped-graphics/backends/metal/metal_context.hh>
#include <shaped-graphics/backends/metal/metal_format.hh>
#include <shaped-graphics/backends/metal/metal_stream.hh>
#include <shaped-graphics/backends/metal/metal_texture.hh>
#include <shaped-graphics/exceptions.hh> // sg::exception, thrown where a recording seam has no error channel

namespace sg::backend::metal
{
namespace
{
/// The resource options an off-frame staging allocation is made with.
/// Shared storage, because the CPU writes or reads it; untracked, for the same reason every other resource here is.
constexpr MTL::ResourceOptions k_transfer_staging_options
    = MTL::ResourceStorageModeShared | MTL::ResourceHazardTrackingModeUntracked;

/// One off-frame transfer's device objects: a staging buffer, an allocator and a command buffer.
/// Any of the three can be refused by the device, which is an allocation failure rather than a broken contract — so
/// this reports it on the deferred error channel and hands back an empty record for the caller to bail on.
struct transfer_resources
{
    MTL::Buffer* staging = nullptr;
    MTL4::CommandAllocator* allocator = nullptr;
    MTL4::CommandBuffer* command_buffer = nullptr;

    [[nodiscard]] bool is_valid() const { return command_buffer != nullptr; }
};

[[nodiscard]] transfer_resources acquire_transfer_resources(metal_context& ctx, isize size_in_bytes, cc::string_view label)
{
    auto out = transfer_resources{};

    out.staging = ctx.device()->newBuffer(NS::UInteger(size_in_bytes), k_transfer_staging_options);
    if (out.staging == nullptr)
    {
        ctx.report_feedback_error(
            sg::device_error_kind::creation_failed,
            cc::format("the metal device refused a {} byte staging buffer for {}", size_in_bytes, label));
        return {};
    }
    out.staging->setLabel(ns_string(label));

    out.allocator = ctx.epochs().lease_transfer_allocator();
    if (out.allocator == nullptr)
    {
        out.staging->release();
        ctx.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused a command "
                                                                          "allocator for an off-frame transfer");
        return {};
    }

    out.command_buffer = ctx.device()->newCommandBuffer();
    if (out.command_buffer == nullptr)
    {
        ctx.epochs().retire_allocator_with_epoch(out.allocator);
        out.staging->release();
        ctx.report_feedback_error(sg::device_error_kind::creation_failed, "the metal device refused a command buffer "
                                                                          "for an off-frame transfer");
        return {};
    }

    ctx.residency().add(out.staging);
    return out;
}

/// Gives back what a transfer acquired but does not commit, having joined the streams instead.
void discard_transfer_resources(metal_context& ctx, transfer_resources const& resources)
{
    ctx.residency().remove(resources.staging);
    resources.staging->release();
    resources.command_buffer->release();
    ctx.epochs().retire_allocator_with_epoch(resources.allocator);
}

/// The encoder a transfer records its copy into; one on the direct queue is ordered against that queue's other work.
[[nodiscard]] MTL4::ComputeCommandEncoder* open_copy_encoder(MTL4::CommandBuffer* command_buffer, bool on_direct_queue)
{
    auto* const encoder = command_buffer->computeCommandEncoder();
    if (on_direct_queue)
        encoder->barrierAfterQueueStages(MTL::StageAll, k_compute_encoder_stages, MTL4::VisibilityOptionDevice);
    return encoder;
}

void close_copy_encoder(MTL4::ComputeCommandEncoder* encoder, bool on_direct_queue)
{
    if (on_direct_queue)
        encoder->barrierAfterStages(k_compute_encoder_stages, MTL::StageAll, MTL4::VisibilityOptionDevice);
    encoder->endEncoding();
}
} // namespace

cc::result<cc::unit> metal_transfer_system::create(metal_context& ctx)
{
    CC_ASSERT(_queue == nullptr, "the transfer system is created once");
    _ctx = &ctx;

    auto const scope = autorelease_scope();

    NS::Error* error = nullptr;
    auto* const descriptor = MTL4::CommandQueueDescriptor::alloc()->init();
    descriptor->setLabel(ns_string("sg transfer queue"));
    _queue = ctx.device()->newMTL4CommandQueue(descriptor, &error);
    descriptor->release();
    if (_queue == nullptr)
        return metal_error(error, "the metal device refused a transfer queue");

    auto* const download_descriptor = MTL4::CommandQueueDescriptor::alloc()->init();
    download_descriptor->setLabel(ns_string("sg download queue"));
    _download_queue = ctx.device()->newMTL4CommandQueue(download_descriptor, &error);
    download_descriptor->release();
    if (_download_queue == nullptr)
        return metal_error(error, "the metal device refused a download queue");

    auto* const stream_descriptor = MTL4::CommandQueueDescriptor::alloc()->init();
    stream_descriptor->setLabel(ns_string("sg stream queue"));
    _stream_queue = ctx.device()->newMTL4CommandQueue(stream_descriptor, &error);
    stream_descriptor->release();
    if (_stream_queue == nullptr)
        return metal_error(error, "the metal device refused a streaming queue");

    _upload_timeline = ctx.device()->newSharedEvent();
    _download_timeline = ctx.device()->newSharedEvent();
    if (_upload_timeline == nullptr || _download_timeline == nullptr)
        return cc::error("the metal device refused a transfer timeline");

    // The transfer queue's work touches the same resources the frame's does, so it needs the same residency set.
    ctx.residency().attach_to(_queue);
    ctx.residency().attach_to(_download_queue);
    ctx.residency().attach_to(_stream_queue);
    return cc::unit{};
}

metal_transfer_system::claimed metal_transfer_system::claim_value(void const* resource,
                                                                  submission_stamp const& stamp,
                                                                  bool is_download)
{
    auto const order = _ctx->lock_submission_order();

    if (pending_stream_wait(resource).event != nullptr)
        return {.behind_stream = _ctx->streams().take_place(resource, stamp, stream_claim::async)};

    // A list still running counts as one that has not started: how long the queue ahead of it takes is anyone's guess.
    if (!_ctx->epochs().has_submission_finished(stamp.get()))
        return {.on_direct_queue = true, .is_download = is_download};

    return _state.lock(
        [&](state& s)
        {
            auto& slot = s.pending_by_resource[resource];
            auto const previous = slot;

            auto& mine = is_download ? slot.download : slot.upload;
            mine = is_download ? s.next_download_value++ : s.next_upload_value++;

            return claimed{.value = mine, .is_download = is_download, .previous = previous};
        });
}

void metal_transfer_system::forget_value(void const* resource, u64 value, bool is_download)
{
    // Only the newest transfer clears the entry, so a resource with two in flight keeps the higher value until both are
    // done — and the map stays empty of resources that have none, which is what makes keying it on an address safe.
    _state.lock(
        [&](state& s)
        {
            auto* const found = s.pending_by_resource.get_ptr(resource);
            if (found == nullptr)
                return;

            auto& mine = is_download ? found->download : found->upload;
            if (mine == value)
                mine = 0;
            if (!found->any())
                (void)s.pending_by_resource.erase(resource);
        });
}

void metal_transfer_system::wait_for_pending(MTL4::CommandQueue* queue, pending_transfers const& pending) const
{
    if (pending.upload > 0)
        queue->wait(_upload_timeline, pending.upload);
    if (pending.download > 0)
        queue->wait(_download_timeline, pending.download);
}

void metal_transfer_system::commit(MTL4::CommandBuffer* command_buffer,
                                   MTL4::CommandAllocator* allocator,
                                   MTL::Buffer* staging,
                                   void const* resource,
                                   submission_stamp& stamp,
                                   claimed const& claim,
                                   cc::unique_function<void()> on_complete)
{
    auto* const pending = &_pending;
    auto* const ctx = _ctx;
    auto* const self = this;
    auto const value = claim.value;
    auto const is_download = claim.is_download;
    auto const on_direct_queue = claim.on_direct_queue;
    auto sink = _ctx->feedback_sink();
    auto finish = std::make_shared<cc::unique_function<void()>>(cc::move(on_complete));

    auto* const options = MTL4::CommitOptions::alloc()->init();
    options->addFeedbackHandler(^void(MTL4::CommitFeedback* feedback) {
      // A transfer command buffer can fail the same way a frame's can, and this handler is the only channel that
      // says so — the validation layer speaks only to stderr.
      if (auto* const error = feedback->error(); error != nullptr)
          sink->report(device_error_kind_of(error), describe_error(error, "a metal transfer command buffer failed"));

      // **Before `finish`, because `finish` drops the last handle this transfer held to `resource`.**
      //
      // The map is keyed on the resource's address, and what makes that safe is an entry existing only while the
      // resource does.
      // Erasing after the handle is gone breaks exactly that: the allocator can hand the address to a new resource
      // first, and this erase then drops ITS pending entry — so the next transfer on the new resource sees no previous
      // value, waits for nothing, and races the one still in flight.
      // It needs an address to be reused, so it surfaces as a stale or zeroed readback long afterwards.
      if (!on_direct_queue)
          self->forget_value(resource, value, is_download);

      (*finish)();

      ctx->residency().remove(staging);
      staging->release();
      command_buffer->release();

      // This handler is the only thing that knows a commit on a transfer queue finished: the epoch tracks the direct one.
      ctx->epochs().return_allocator_from_callback(allocator);

      // Last, and after `on_complete` has dropped the resource handle it held: a waiter released by this counter must
      // find every lifetime this transfer extended already given back.
      //
      // Reaching zero is what `are_transfers_drained` reports, so the completion machinery has to be told.
      // Routed through the sink because this runs on Apple's queue, possibly after shutdown.
      if (pending->fetch_sub(1, std::memory_order_acq_rel) == 1)
          sink->notify_drained();
    });

    if (on_direct_queue)
    {
        // One step of the submission order, as a list's submit is: reading what came before, taking a token and committing.
        // A list submitted since the claim is one the caller did not order against this transfer, so waiting for it too is sound.
        auto const order = _ctx->lock_submission_order();
        auto const prior = stamp.get();
        auto const previous = pending_value_for(resource);
        auto const token = _ctx->epochs().claim_submission_token();
        stamp.raise(u64(token));
        _ctx->direct().run(
            [this, command_buffer, options, prior, previous, token]
            {
                auto* const queue = _ctx->queue();
                if (prior > 0)
                    queue->wait(_ctx->epochs().submission_timeline(), prior);
                wait_for_pending(queue, previous);
                _ctx->residency().commit(queue, command_buffer, options);
                _ctx->epochs().signal_submission(token);
                options->release();
            });
        return;
    }

    auto* const queue = is_download ? _download_queue : _queue;
    wait_for_pending(queue, claim.previous);
    _ctx->residency().commit(queue, command_buffer, options);
    options->release();
    queue->signalEvent(is_download ? _download_timeline : _upload_timeline, claim.value);
}

pending_transfers metal_transfer_system::pending_value_for(void const* resource) const
{
    return _state.lock(
        [&](state& s) -> pending_transfers
        {
            auto const* const found = s.pending_by_resource.get_ptr(resource);
            return found != nullptr ? *found : pending_transfers{};
        });
}

void metal_transfer_system::upload_to_buffer(sg::raw_buffer_handle buffer,
                                             cc::pinned_data<byte const> const& data,
                                             isize offset_in_bytes)
{
    CC_ASSERT(buffer != nullptr, "async upload target buffer is null");
    CC_ASSERT(!buffer->is_expired(), "async upload target is a transient resource used past its epoch");
    CC_ASSERT(buffer->usage().has(sg::buffer_usage::copy_dst), "async upload target lacks copy_dst usage");
    CC_ASSERT(offset_in_bytes >= 0, "async upload offset must be non-negative");
    CC_ASSERT(offset_in_bytes + data.size() <= buffer->size_in_bytes(), "async upload range exceeds the buffer");

    // ctx.upload forwards an empty upload here unchecked, and nothing is the right thing to do with it.
    if (data.empty())
        return;

    auto const scope = autorelease_scope();

    auto const resources = acquire_transfer_resources(*_ctx, data.size(), "sg async upload");
    if (!resources.is_valid())
        return; // reported on the deferred error channel, which is the only one an upload has

    auto* const staging = resources.staging;

    // The CPU copy happens now, on the calling thread, which is what lets the pin be released as soon as the GPU copy
    // is recorded rather than held until it runs.
    cc::memcpy(staging->contents(), data.data(), size_t(data.size()));

    // Held past the commit below: a value claimed here must be the value signalled next on its queue.
    auto const submit_guard = _submit.lock_scoped();
    auto const& mtl_buffer = static_cast<metal_buffer const&>(*buffer);
    auto const claim = claim_value(buffer.get(), mtl_buffer.submission(), false);
    if (auto const& place = claim.behind_stream; place.has_value())
    {
        discard_transfer_resources(*_ctx, resources);
        _ctx->streams().queue_upload(cc::move(buffer), data, offset_in_bytes, place.value());
        return;
    }
    _pending.fetch_add(1, std::memory_order_acq_rel);

    auto* const allocator = resources.allocator;
    auto* const command_buffer = resources.command_buffer;
    command_buffer->beginCommandBuffer(allocator);

    auto* const encoder = open_copy_encoder(command_buffer, claim.on_direct_queue);
    encoder->copyFromBuffer(staging, 0, mtl_buffer.buffer(), NS::UInteger(offset_in_bytes), NS::UInteger(data.size()));
    close_copy_encoder(encoder, claim.on_direct_queue);
    command_buffer->endCommandBuffer();

    // **The destination is held until the copy completes, and released explicitly rather than by the handler dying.**
    //
    // The buffer's own deferred deletion is gated on the epoch, not on this transfer — so a caller that drops its last
    // handle right after issuing an upload would otherwise have the MTLBuffer freed while the copy is still running.
    // The explicit reset matters because a handler's captures are destroyed when the handler is, which is after it
    // returns: a waiter released by the pending counter would otherwise still see the handle alive.
    //
    // The pin is NOT held: the bytes were copied into staging above, on this thread.
    auto held = std::make_shared<sg::raw_buffer_handle>(cc::move(buffer));
    commit(command_buffer, allocator, staging, held->get(), mtl_buffer.submission(), claim, [held] { held->reset(); });
}

sg::bytes_future metal_transfer_system::download_from_buffer(sg::raw_buffer_handle buffer,
                                                             isize offset_in_bytes,
                                                             isize size_in_bytes)
{
    CC_ASSERT(buffer != nullptr, "async download source buffer is null");
    CC_ASSERT(!buffer->is_expired(), "async download source is a transient resource used past its epoch");
    CC_ASSERT(buffer->usage().has(sg::buffer_usage::copy_src), "async download source lacks copy_src usage");
    CC_ASSERT(offset_in_bytes >= 0 && size_in_bytes >= 0, "async download range must be non-negative");
    CC_ASSERT(offset_in_bytes + size_in_bytes <= buffer->size_in_bytes(), "async download range exceeds the buffer");

    if (size_in_bytes == 0)
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_ready_completion());

    auto const scope = autorelease_scope();

    auto const resources = acquire_transfer_resources(*_ctx, size_in_bytes, "sg async download");
    if (!resources.is_valid())
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_cancelled_completion());

    auto* const staging = resources.staging;

    // Held past the commit below: a value claimed here must be the value signalled next on its queue.
    auto const submit_guard = _submit.lock_scoped();
    auto const& mtl_buffer = static_cast<metal_buffer const&>(*buffer);
    auto const claim = claim_value(buffer.get(), mtl_buffer.submission(), true);
    if (auto const& place = claim.behind_stream; place.has_value())
    {
        discard_transfer_resources(*_ctx, resources);
        return _ctx->streams().queue_download(cc::move(buffer), offset_in_bytes, size_in_bytes, place.value());
    }
    _pending.fetch_add(1, std::memory_order_acq_rel);

    auto* const allocator = resources.allocator;
    auto* const command_buffer = resources.command_buffer;
    command_buffer->beginCommandBuffer(allocator);

    auto* const encoder = open_copy_encoder(command_buffer, claim.on_direct_queue);
    encoder->copyFromBuffer(mtl_buffer.buffer(), NS::UInteger(offset_in_bytes), staging, 0, NS::UInteger(size_in_bytes));
    close_copy_encoder(encoder, claim.on_direct_queue);
    command_buffer->endCommandBuffer();

    auto destination = cc::pinned_data<byte>::create_uninitialized(size_in_bytes);
    auto completion = cc::make_async_manual<cc::unit>();

    // A WEAK pin, because dropping the future must cancel the copy.
    // The GPU work still runs — it is already committed — but the copy out is skipped and the completion never
    // settles, which is what "cancelled" means on this channel.
    auto weak_destination = std::weak_ptr<void const>(destination.pin());
    auto destination_span = destination.span();
    auto held_buffer = std::make_shared<sg::raw_buffer_handle>(cc::move(buffer));
    commit(command_buffer, allocator, staging, held_buffer->get(), mtl_buffer.submission(), claim,
           [held_buffer, weak_destination, destination_span, staging, size_in_bytes, completion]
           {
               if (auto const alive = weak_destination.lock(); alive != nullptr)
               {
                   cc::memcpy(destination_span.data(), staging->contents(), size_t(size_in_bytes));
                   completion->push_value(cc::unit{});
               }
               held_buffer->reset();
           });

    return sg::bytes_future(cc::pinned_data<byte const>(cc::move(destination)), cc::move(completion));
}

void metal_transfer_system::upload_to_texture(sg::raw_texture_handle texture,
                                              cc::pinned_data<byte const> const& pixels,
                                              sg::subresource_index const& subresource,
                                              sg::texture_region const& region)
{
    CC_ASSERT(texture != nullptr, "async upload target texture is null");
    CC_ASSERT(!texture->is_expired(), "async upload target is a transient texture used past its epoch");
    CC_ASSERT(texture->usage().has(sg::texture_usage::copy_dst), "async upload target texture lacks copy_dst usage");

    // The region arrives resolved: sg has defaulted it to the whole subresource, bounds-checked it, and skipped it when
    // empty.
    auto const layout = staging_layout_of(texture->description().format, region);
    CC_ASSERT(pixels.size() == layout.size_in_bytes, "async upload pixel data size does not match the copy region");

    if (layout.size_in_bytes == 0)
        return;

    auto const scope = autorelease_scope();

    auto const resources = acquire_transfer_resources(*_ctx, layout.size_in_bytes, "sg async texture upload");
    if (!resources.is_valid())
        return;

    auto* const staging = resources.staging;
    cc::memcpy(staging->contents(), pixels.data(), size_t(layout.size_in_bytes));

    // Held past the commit below: a value claimed here must be the value signalled next on its queue.
    auto const submit_guard = _submit.lock_scoped();
    auto const& mtl_texture = static_cast<metal_texture const&>(*texture);
    auto const claim = claim_value(texture.get(), mtl_texture.submission(), false);
    if (auto const& place = claim.behind_stream; place.has_value())
    {
        discard_transfer_resources(*_ctx, resources);
        _ctx->streams().queue_upload(cc::move(texture), pixels, subresource, region, place.value());
        return;
    }
    _pending.fetch_add(1, std::memory_order_acq_rel);

    auto* const allocator = resources.allocator;
    auto* const command_buffer = resources.command_buffer;
    command_buffer->beginCommandBuffer(allocator);

    auto* const encoder = open_copy_encoder(command_buffer, claim.on_direct_queue);
    encoder->copyFromBuffer(
        staging, 0, NS::UInteger(layout.bytes_per_row), NS::UInteger(layout.bytes_per_image),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])),
        mtl_texture.texture(), NS::UInteger(subresource.array_layer), NS::UInteger(subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])));
    close_copy_encoder(encoder, claim.on_direct_queue);
    command_buffer->endCommandBuffer();

    auto held = std::make_shared<sg::raw_texture_handle>(cc::move(texture));
    commit(command_buffer, allocator, staging, held->get(), mtl_texture.submission(), claim, [held] { held->reset(); });
}

sg::bytes_future metal_transfer_system::download_from_texture(sg::raw_texture_handle texture,
                                                              sg::subresource_index const& subresource,
                                                              sg::texture_region const& region)
{
    CC_ASSERT(texture != nullptr, "async download source texture is null");
    CC_ASSERT(!texture->is_expired(), "async download source is a transient texture used past its epoch");
    CC_ASSERT(texture->usage().has(sg::texture_usage::copy_src), "async download source texture lacks copy_src usage");

    auto const layout = staging_layout_of(texture->description().format, region);
    if (layout.size_in_bytes == 0)
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_ready_completion());

    auto const scope = autorelease_scope();

    auto const resources = acquire_transfer_resources(*_ctx, layout.size_in_bytes, "sg async texture download");
    if (!resources.is_valid())
        return sg::bytes_future(cc::pinned_data<byte const>(), sg::make_cancelled_completion());

    auto* const staging = resources.staging;

    // Held past the commit below: a value claimed here must be the value signalled next on its queue.
    auto const submit_guard = _submit.lock_scoped();
    auto const& mtl_texture = static_cast<metal_texture const&>(*texture);
    auto const claim = claim_value(texture.get(), mtl_texture.submission(), true);
    if (auto const& place = claim.behind_stream; place.has_value())
    {
        discard_transfer_resources(*_ctx, resources);
        return _ctx->streams().queue_download(cc::move(texture), subresource, region, place.value());
    }
    _pending.fetch_add(1, std::memory_order_acq_rel);

    auto* const allocator = resources.allocator;
    auto* const command_buffer = resources.command_buffer;
    command_buffer->beginCommandBuffer(allocator);

    auto* const encoder = open_copy_encoder(command_buffer, claim.on_direct_queue);
    encoder->copyFromTexture(
        mtl_texture.texture(), NS::UInteger(subresource.array_layer), NS::UInteger(subresource.mip_level),
        MTL::Origin(NS::UInteger(region.offset[0]), NS::UInteger(region.offset[1]), NS::UInteger(region.offset[2])),
        MTL::Size(NS::UInteger(region.size[0]), NS::UInteger(region.size[1]), NS::UInteger(region.size[2])), staging, 0,
        NS::UInteger(layout.bytes_per_row), NS::UInteger(layout.bytes_per_image));
    close_copy_encoder(encoder, claim.on_direct_queue);
    command_buffer->endCommandBuffer();

    auto destination = cc::pinned_data<byte>::create_uninitialized(layout.size_in_bytes);
    auto completion = cc::make_async_manual<cc::unit>();
    auto weak_destination = std::weak_ptr<void const>(destination.pin());
    auto destination_span = destination.span();
    auto const size_in_bytes = layout.size_in_bytes;

    auto held = std::make_shared<sg::raw_texture_handle>(cc::move(texture));
    commit(command_buffer, allocator, staging, held->get(), mtl_texture.submission(), claim,
           [held, weak_destination, destination_span, staging, size_in_bytes, completion]
           {
               if (auto const alive = weak_destination.lock(); alive != nullptr)
               {
                   cc::memcpy(destination_span.data(), staging->contents(), size_t(size_in_bytes));
                   completion->push_value(cc::unit{});
               }
               held->reset();
           });

    return sg::bytes_future(cc::pinned_data<byte const>(cc::move(destination)), cc::move(completion));
}

void metal_transfer_system::commit_stream_batch(MTL4::CommandBuffer* command_buffer,
                                                MTL4::CommandAllocator* allocator,
                                                cc::unique_function<void()> on_complete)
{
    _pending.fetch_add(1, std::memory_order_acq_rel);

    auto* const pending = &_pending;
    auto* const ctx = _ctx;
    auto sink = _ctx->feedback_sink();
    auto finish = std::make_shared<cc::unique_function<void()>>(cc::move(on_complete));

    auto* const options = MTL4::CommitOptions::alloc()->init();
    options->addFeedbackHandler(^void(MTL4::CommitFeedback* feedback) {
      // The stream queue fails like the other two, and a lost device has to engage from whichever queue sees it first.
      if (auto* const error = feedback->error(); error != nullptr)
          sink->report(device_error_kind_of(error), describe_error(error, "a metal streaming command buffer failed"));

      (*finish)();

      // The stream queue's own progress, which the epoch cannot report: it tracks the direct queue.
      ctx->epochs().return_allocator_from_callback(allocator);

      if (pending->fetch_sub(1, std::memory_order_acq_rel) == 1)
          sink->notify_drained();
    });

    _ctx->residency().commit(_stream_queue, command_buffer, options);
    options->release();

    // No value signalled here: a streaming batch is one slice of a transfer, and what a waiter waits for is the
    // transfer ending — which is the per-resource stream timeline rather than this one.
}

u64 metal_transfer_system::reserve_stream_value(void const* resource, stream_claim claim)
{
    return _state.lock(
        [&](state& s)
        {
            auto& timeline = s.stream_timelines[resource];
            if (timeline.event == nullptr)
            {
                // Thrown rather than returned: this is reached from a recording seam with no error channel of its own,
                // and a stream whose timeline nobody signals parks every command list that ever waits on it.
                timeline.event = _ctx->device()->newSharedEvent();
                if (timeline.event == nullptr)
                    throw sg::exception("the metal device refused a streaming timeline");
            }
            auto const value = timeline.next_value++;
            if (claim != stream_claim::region)
                timeline.last_list_value = value;
            if (claim == stream_claim::resource)
                timeline.last_warning_value = value;
            return value;
        });
}

void metal_transfer_system::signal_stream_value(void const* resource, u64 value)
{
    _state.lock(
        [&](state& s)
        {
            auto* const timeline = s.stream_timelines.get_ptr(resource);
            if (timeline == nullptr || timeline->event == nullptr)
                return;

            timeline->ended_early.push_back(value);
            auto const before = timeline->event->signaledValue();
            auto reached = before;
            for (auto i = isize(0); i < timeline->ended_early.size();)
                if (timeline->ended_early[i] <= reached + 1)
                {
                    reached = cc::max(reached, timeline->ended_early[i]);
                    timeline->ended_early.remove_at_unordered(i);
                    i = 0; // what was passed over may be next now
                }
                else
                    ++i;
            if (reached > before)
                timeline->event->setSignaledValue(reached);
        });

    // Outside the lock above: what it runs commits lists, which takes locks of their own.
    _ctx->direct().release_reached();
}

bool metal_transfer_system::is_stream_turn(void const* resource, u64 value) const
{
    return _state.lock(
        [&](state& s)
        {
            auto const* const timeline = s.stream_timelines.get_ptr(resource);
            return timeline == nullptr || timeline->event->signaledValue() + 1 >= value;
        });
}

metal_transfer_system::stream_wait metal_transfer_system::pending_stream_wait(void const* resource) const
{
    return _state.lock(
        [&](state& s) -> stream_wait
        {
            auto const* const timeline = s.stream_timelines.get_ptr(resource);
            if (timeline == nullptr || timeline->event == nullptr)
                return {};

            // `next_value` is one past the highest reserved, and a value already signalled needs no wait.
            auto const highest = timeline->next_value - 1;
            auto const reached = timeline->event->signaledValue();
            if (highest == 0 || reached >= highest)
                return {};
            return {.event = timeline->event,
                    .value = highest,
                    .list_value = timeline->last_list_value > reached ? timeline->last_list_value : 0,
                    .warn_value = timeline->last_warning_value > reached ? timeline->last_warning_value : 0};
        });
}

void metal_transfer_system::shutdown()
{
    if (_queue == nullptr)
        return;

    // Every outstanding transfer has to finish before the queue and the timeline go, and a handler still in flight
    // touches both.
    while (_pending.load(std::memory_order_acquire) > 0)
        cc::this_thread_yield();

    _state.lock(
        [](state& s)
        {
            for (auto&& [resource, timeline] : s.stream_timelines)
                if (timeline.event != nullptr)
                    timeline.event->release();
            s.stream_timelines.clear();
        });

    _upload_timeline->release();
    _upload_timeline = nullptr;
    _download_timeline->release();
    _download_timeline = nullptr;
    _stream_queue->release();
    _stream_queue = nullptr;
    _download_queue->release();
    _download_queue = nullptr;
    _queue->release();
    _queue = nullptr;
    _ctx = nullptr;
}
} // namespace sg::backend::metal

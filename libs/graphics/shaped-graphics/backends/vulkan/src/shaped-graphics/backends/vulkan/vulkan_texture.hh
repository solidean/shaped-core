#pragma once

#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <clean-core/thread/atomic.hh>
#include <clean-core/thread/mutex.hh>
#include <shaped-graphics/backends/vulkan/fwd.hh>
#include <shaped-graphics/backends/vulkan/vulkan_buffer.hh> // ctx_acquire_completion_group
#include <shaped-graphics/backends/vulkan/vulkan_common.hh>
#include <shaped-graphics/backends/vulkan/vulkan_completion_group.hh>
#include <shaped-graphics/backends/vulkan/vulkan_texture_access.hh>
#include <shaped-graphics/barrier/transfer_pin.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/raw_texture.hh>

namespace sg::backend::vulkan
{
/// Mints the process-unique stamp behind vulkan_texture::_identity.
[[nodiscard]] u64 next_texture_identity();
} // namespace sg::backend::vulkan

/// Vulkan implementation of sg::raw_texture.
/// Holds the VkImage and either its own device-local VkDeviceMemory or the heap it is placed in.
/// There is no layout tracking yet, so a texture is creatable but unusable in a command list until layout transitions land.
class sg::backend::vulkan::vulkan_texture final : public sg::raw_texture
{
public:
    vulkan_texture(vulkan_context& ctx,
                   sg::epoch created_in,
                   sg::texture_description const& desc,
                   VkImage image,
                   VkDeviceMemory memory,
                   bool owns_image = true,
                   cc::optional<sg::texture_layout> current_layout = {})
      : sg::raw_texture(desc),
        _ctx(ctx),
        _live(ctx_base_of(ctx)),
        _creation_epoch(created_in),
        _image(image),
        _memory(memory),
        _owns_image(owns_image),
        _access(
            vulkan_texture_access(subresource_extent_of(desc), current_layout.value_or(desc.resolved_initial_layout())))
    {
        // An image already in a layout owes no transition out of UNDEFINED.
        if (current_layout.has_value())
            _access.lock([](vulkan_texture_access& a) { a.mark_in_resting_layout(); });

        // A timeline only where a transfer is even possible — see the same rule on vulkan_buffer.
        if (desc.usage.has(sg::texture_usage::copy_dst))
            _upload_group = ctx_acquire_completion_group(ctx);
        if (desc.usage.has(sg::texture_usage::copy_src))
            _download_group = ctx_acquire_completion_group(ctx);
    }

    // Deferred deletion: hands the GPU handles and finalizers to the context, freed once the owning epoch retires.
    // Freeing them here could pull memory out from under a GPU still reading them.
    // Body in vulkan_texture.cc.
    ~vulkan_texture() override;

    /// Stages the GPU handles for deferred deletion and clears them; idempotent.
    /// Both expiry and destruction run it, and whichever comes first owns the release.
    void release_storage() const;

    // Body in vulkan_texture.cc, where the context is complete.
    void set_debug_name(cc::string_view name) const override;

protected:
    // A transient texture expires when its epoch advances — dedicated storage today, but the contract is the same.
    void on_expired() const override;

public:
    /// Accumulate one declared access over `range`, entering an untouched box at `layout`.
    /// Thread-safe.
    sg::impl::member_track declare_access(sg::command_list_slot slot,
                                          sg::subresource_range range,
                                          sg::pipeline_stage_flags stages,
                                          sg::access_flags access,
                                          sg::texture_layout layout,
                                          bool from_array_application = false) const
    {
        return _access.lock([&](vulkan_texture_access& a)
                            { return a.declare(slot, range, stages, access, layout, from_array_application); });
    }

    /// Whether any async or streaming transfer of this texture has been enqueued and not yet completed.
    ///
    /// A command list that touches such a texture must not move its layout, even though it waits for the transfer and
    /// therefore runs after it: the validation layer reads submit-call order, and a list's entry barrier is submitted
    /// before the copy of a transfer whose actor has not got to it yet.
    /// Moving the layout there would make that copy name a layout the image has left.
    [[nodiscard]] bool has_pending_transfer() const
    {
        auto const pending = [](vulkan_completion_group_handle const& group, u64 value)
        { return group != nullptr && value != 0 && !group->has_reached(value); };

        return pending(_upload_group, _pending_async_upload_value.load(cc::memory_order_acquire))
            || pending(_upload_group, _pending_stream_copy_value.load(cc::memory_order_acquire))
            || pending(_download_group, _pending_async_download_value.load(cc::memory_order_acquire))
            || pending(_download_group, _pending_stream_download_value.load(cc::memory_order_acquire));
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
        return _access.lock([&](vulkan_texture_access& a) { return a.current_layout_of(range); });
    }

    /// Claims the one-time UNDEFINED -> resting transition for the caller, or false if someone already has.
    /// Thread-safe.
    /// Called from a submit path, so the claimer is the first to actually run.
    [[nodiscard]] bool claim_initial_transition() const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.claim_initial_transition(); });
    }

    /// Claims the one-time transition for an upload, which submits it on the transfer queue straight to `layout`, and
    /// returns the value on `_upload_group` that submit signals — or 0 when someone already claimed it.
    /// The value is reserved only on a win, under the same lock as the claim, so it precedes every upload value
    /// reserved after it.
    /// Thread-safe.
    [[nodiscard]] u64 claim_initial_transition_for_upload(sg::texture_layout layout) const
    {
        return _access.lock(
            [&](vulkan_texture_access& a) -> u64
            {
                if (!a.needs_initial_transition())
                    return 0;
                auto const value = _upload_group->reserve();
                [[maybe_unused]] bool const won = a.claim_initial_transition_for_upload(layout, value);
                CC_ASSERT(won, "the claim was checked under this lock");
                return value;
            });
    }

    /// An upload's completion value and scheduling sequence, taken together.
    struct upload_ticket
    {
        u64 value = 0;
        u64 sequence = 0;
    };

    /// Reserves an upload's completion value on `_upload_group` and draws its sequence from `next_sequence`, under the
    /// texture's lock, so two uploads into this texture get values in the same order as their sequences.
    /// The actor retires a family in sequence order, and a timeline rejects a signal that would move it backwards.
    [[nodiscard]] upload_ticket reserve_upload(cc::atomic<u64>& next_sequence) const
    {
        return _access.lock(
            [&](vulkan_texture_access&)
            {
                auto const value = _upload_group->reserve();
                return upload_ticket{.value = value, .sequence = next_sequence.fetch_add(1, cc::memory_order_relaxed)};
            });
    }

    /// The value on `_upload_group` whose submit ran the initial transition, or 0 when a command list ran it.
    /// Every list touching the texture waits on it, since that barrier ran on the transfer queue.
    [[nodiscard]] u64 initial_transition_upload_value() const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.initial_transition_upload_value(); });
    }

    /// Whether the image is still in the layout vkCreateImage left it in.
    /// A hint at record time: another list may claim the transition before this one submits, which is why the set it
    /// feeds is tentative and claim_initial_transition is what decides.
    [[nodiscard]] bool needs_initial_transition() const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.needs_initial_transition(); });
    }

    /// The layout this texture starts in before anything has used it — what the initial transition targets.
    [[nodiscard]] sg::texture_layout resting_layout() const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.resting_layout(); });
    }

    /// Test-and-set the per-op pending flag; true only the first time since the last flush.
    [[nodiscard]] bool mark_pending_barrier(sg::command_list_slot slot) const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.mark_pending_barrier(slot); });
    }

    /// Test-and-set the finalize-set flag; true only the first time for this slot.
    [[nodiscard]] bool mark_recorded(sg::command_list_slot slot) const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.mark_recorded(slot); });
    }

    /// The per-subresource barriers satisfying everything declared for `slot` since the last flush.
    [[nodiscard]] cc::small_vector<vulkan_subresource_barrier, 4> flush_access(sg::command_list_slot slot) const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.flush(slot); });
    }

    /// `slot`'s list was submitted: its layouts become the current ones, and the barriers returned are the entry
    /// transitions the caller prepends to that same submit.
    [[nodiscard]] cc::small_vector<vulkan_subresource_barrier, 4> finalize_slot(sg::command_list_slot slot) const
    {
        return _access.lock([&](vulkan_texture_access& a) { return a.finalize(slot); });
    }

    /// `slot`'s list was dropped; its work never runs, so the current layout is untouched.
    void discard_slot(sg::command_list_slot slot) const
    {
        _access.lock([&](vulkan_texture_access& a) { a.discard(slot); });
    }

    vulkan_context& _ctx;             // creating context — outlives this texture
    sg::context::live_resource _live; // counts this resource alive against _ctx, construction to destruction
    sg::epoch _creation_epoch;        // epoch this texture was created in (immutable identity / diagnostics)

    /// Process-unique for the life of the context, and the key the image view cache is built on.
    /// The address is NOT a usable identity there: it is reusable the moment this object dies, while the cache
    /// entries naming it survive until the owning epoch retires — see vulkan_view_desc.hh.
    u64 _identity = next_texture_identity();
    // Mutable because release_storage() is const: expiry is a lifetime event on a const handle.
    mutable VkImage _image = VK_NULL_HANDLE;
    mutable VkDeviceMemory _memory = VK_NULL_HANDLE;
    /// The heap a placed texture is bound into, which _memory then is not; null for a dedicated one.
    sg::memory_heap_handle _heap;

    /// The completion timelines and cross-queue stamps, exactly as on vulkan_buffer — see the notes there.
    vulkan_completion_group_handle _upload_group;
    vulkan_completion_group_handle _download_group;
    mutable cc::atomic<u64> _pending_async_upload_value = {0};
    mutable cc::atomic<u64> _last_used_submission_token = {0};
    mutable cc::atomic<u64> _pending_async_download_value = {0};
    mutable cc::atomic<u64> _pending_stream_copy_value = {0};
    mutable cc::atomic<u64> _pending_stream_download_value = {0};

    /// False for a *borrowed* image, which something else owns — a swapchain's, whose images belong to the
    /// VkSwapchainKHR and are destroyed with it.
    /// The wrapper still tracks access, which is what lets a back buffer flow through the ordinary barrier path
    /// rather than being special-cased at every use.
    bool _owns_image = true;

    // Guarded because concurrent command lists may record against the same texture.
    // Mutable so a const handle can still track access: tracking is bookkeeping about the texture, not a change to it.
    mutable cc::mutex<vulkan_texture_access> _access;
    /// what this texture's transfers in flight hold in their layout
    mutable cc::mutex<sg::impl::transfer_pin> _transfer_pin;

    /// An attachment view a rendering scope used, and the epoch that created it.
    struct attachment_view
    {
        sg::epoch epoch = sg::epoch::invalid;
        sg::texture_view_dimension dimension = sg::texture_view_dimension::tex_2d;
        sg::pixel_format format = sg::pixel_format::undefined;
        sg::subresource_range range;
        VkImageView view = VK_NULL_HANDLE;
    };

    /// The attachment views rendering scopes used, matched on the whole view description and appended on a miss.
    ///
    /// **An entry is valid only in the epoch it names.**
    /// Its view is destroyed when that epoch retires, so an entry from an earlier epoch holds a handle that may already
    /// be gone, and acquire_attachment_view reuses the entry rather than reading it.
    /// So the vector holds as many entries as the busiest epoch used distinct views.
    /// Guarded on its own, apart from `_access`, since concurrent lists rendering to one texture take it per scope.
    mutable cc::mutex<cc::vector<attachment_view>> _attachment_views;
};

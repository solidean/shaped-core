#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/thread/atomic.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/texture.hh>
#include <shaped-rendering/dlss_rr_routine.hh>
#include <shaped-rendering/fwd.hh>
#include <shaped-rendering/reconstruct.hh>
#include <typed-geometry/linalg/vec.hh>

#include <memory> // std::shared_ptr, which is how a stream shares its open instance

/// The NGX seam: everything `sr::dlss_rr_routine` needs from NVIDIA's SDK, with none of its headers.
///
/// Two implementations, chosen by the build: `dlss_ngx.cc` where the SDK was fetched and dx12 exists, `dlss_null.cc`
/// otherwise.
/// That is what lets the routine and its whole public surface exist unconditionally — a caller naming `dlss_rr` always
/// compiles, and only the answer changes.
///
/// Everything here is dx12-only, because a vendor member needs `sg::backend::dx12::dx12_native_scope` to hand foreign
/// code a command list and no other backend has one.
///
/// **NGX is not thread-safe**, so every call into it, from every function below, is serialized by one process-wide lock.
namespace sr::impl
{
/// NGX opened for one device, by `dlss_open`; defined by the implementation.
///
/// Shared by the routine that opened it and every stream created under it, so a stream released after the routine's
/// close still has a record to find the close on.
struct dlss_instance;

/// One stream's feature, its own parameter map, and what it was created with.
///
/// `feature` and `params` are NGX objects kept opaque, so this header stays NVIDIA-free.
/// The map is per stream because evaluate writes its per-frame values into it, and two streams sharing one would
/// race even under the lock, one stream's values surviving into the other's call.
struct dlss_stream
{
    void* feature = nullptr;
    void* params = nullptr;
    std::shared_ptr<dlss_instance> instance;
    dlss_feature_size size;
    /// The `reconstruct_history` lineage that last held it, 0 while none has; only that one takes it back once it ran an evaluation.
    u64 lineage = 0;
    /// How many evaluations it ran, which is what the cache keeps features by.
    u64 frames_used = 0;
    /// The instance's clock when it was last made, evaluated or handed back, which orders the barely used ones.
    u64 touched = 0;
    /// Set once `dlss_release_stream` released the feature; shared, so it outlives the stream for whoever watches it.
    std::shared_ptr<cc::atomic<bool>> released = std::make_shared<cc::atomic<bool>>(false);
};

/// One evaluation's resources and per-frame values.
///
/// Every texture is at the input extent except `output`, which is the contract `sr::reconstruct_inputs` already states.
/// A texture left empty is one this call does not carry; the implementation refuses when NGX requires it.
struct dlss_eval_desc
{
    sg::texture_2d color;
    sg::texture_2d albedo;
    sg::texture_2d specular_albedo;
    sg::texture_2d normal;
    sg::texture_2d roughness;
    sg::texture_2d depth;
    sg::texture_2d motion;
    sg::texture_2d output;

    /// The specular ray's hit distance, in r and in world units; empty where the caller has none, which NGX takes as optional.
    /// It reprojects reflections in world space, so it travels with the camera's own matrices.
    sg::texture_2d specular_hit_distance;
    tg::mat4f world_to_view = tg::mat4f::identity;
    tg::mat4f view_to_clip = tg::mat4f::identity;

    /// This frame's sub-pixel offset of the primary rays, in input pixels.
    tg::vec2f jitter = tg::vec2f(0, 0);

    /// Whether this call starts from no history — a first call, a new extent, or a camera cut.
    bool reset = false;

    /// The multiplier the caller will apply before display, which is how NGX judges how bright a pixel ends up.
    f32 exposure = 1.0f;
};

/// Whether Ray Reconstruction can run here: compiled in, dx12, and the driver reporting the feature available.
///
/// Answered from the open instance when the device has one.
/// Otherwise NGX is probed and shut down again, and the answer cached per adapter: it is a property of the adapter and
/// driver rather than of a device, and an adapter's LUID is never reused the way a freed device's address is.
[[nodiscard]] bool dlss_is_available(sg::context const& ctx);

/// Opens NGX for `ctx`'s device and keeps its capability map; null where it cannot run.
///
/// A device already open hands back the same record, counted, so an evicted routine's pending close cannot shut down
/// the instance its replacement opened.
[[nodiscard]] std::shared_ptr<dlss_instance> dlss_open(sg::context& ctx);

/// Gives up one `dlss_open`; the last one releases every stream still alive under it, then shuts NGX down for the device.
///
/// **The GPU must be done with every stream of it**, so a caller registers this through `ctx.defer_until_retired`
/// rather than calling it directly.
/// The record itself lives on while a stream holds it, marked closed.
void dlss_close(std::shared_ptr<dlss_instance> const& instance);

/// A stream for `size` for the history of `lineage`: one the instance's cache holds, or one made now, its initialization recorded onto `cmd`.
/// From the cache it takes one that history used itself, or one no evaluation ran on yet:
/// a reset leaves something of a feature's last stream, about 1% of its first frame, measured, so no stream takes another's.
/// What it hands out may carry the history's own past, so a caller resets it on its first evaluation.
/// Null when it could not be made, which is logged on sr's domain.
[[nodiscard]] dlss_stream* dlss_take_stream(sg::command_list& cmd,
                                            std::shared_ptr<dlss_instance> const& instance,
                                            dlss_feature_size const& size,
                                            u64 lineage);

/// Hands `stream` back to its instance's cache, which then releases the least used features past its capacity.
/// **The GPU must be done with it**, as for `dlss_release_stream`; a stream whose instance was closed is deleted instead.
void dlss_return_stream(dlss_stream* stream);

/// Makes the streams for `sizes` that the cache lacks, into the cache, on the calling thread, which this blocks until the GPU ran their initialization.
/// Recorded on a queue, allocator and list of its own rather than sg's, whose lists live within an epoch another thread advances.
void dlss_make_ahead(sg::context& ctx,
                     std::shared_ptr<dlss_instance> const& instance,
                     cc::span<dlss_feature_size const> sizes);

/// Releases the feature and the parameter map, then deletes `stream`; null is a no-op.
///
/// **The GPU must be done with it.** NGX frees device memory here, and a stream released while a frame that used it
/// is still in flight is a use-after-free with no diagnostic — so it runs through `ctx.defer_until_retired`.
/// A stream whose instance was already closed was released by that close, so the struct is deleted without calling NGX.
void dlss_release_stream(dlss_stream* stream);

/// The flag `history`'s stream sets once it is released, null where it holds none, for a test to see when that happens.
/// It names this one stream, so streams other code releases meanwhile do not move it.
[[nodiscard]] std::shared_ptr<cc::atomic<bool> const> dlss_released_flag(reconstruct_history const& history);

/// The stream `history` holds, as an identity for a test to compare; null where it holds none.
[[nodiscard]] void const* dlss_stream_of(reconstruct_history const& history);

/// Whether the cache of the instance open for `ctx`'s device holds `stream`, one `dlss_stream_of` named.
[[nodiscard]] bool dlss_is_cached(sg::context const& ctx, void const* stream);

/// The stream of `size` that cache would hand out next, null where it holds none.
[[nodiscard]] void const* dlss_cached_stream(sg::context const& ctx, dlss_feature_size const& size);

/// How many streams that cache holds; 0 when no instance is open.
[[nodiscard]] int dlss_cached_count(sg::context const& ctx);

/// How many `dlss_open` calls the instance open for `ctx`'s device answers, or 0 when none is open.
/// A test reads it to see that every open has its close: one left over keeps NGX open for the device until exit.
[[nodiscard]] int dlss_open_count(sg::context const& ctx);

/// Records one evaluation onto `cmd`, inside a native scope that barriers every resource it names.
/// False when NGX refused it, which is logged.
[[nodiscard]] bool dlss_evaluate(sg::command_list& cmd, dlss_stream& stream, dlss_eval_desc const& desc);
} // namespace sr::impl

#pragma once

#include <shaped-graphics/fwd.hh> // sg's door to <memory>, which the context's command-list methods need

/// Forward declarations for the Metal backend.

namespace sg::backend::metal
{
class autorelease_scope;       // an NSAutoreleasePool held for a block (see metal_common.hh)
struct pending_transfers;      // what a resource still owes each transfer queue (see metal_common.hh)
struct submission_stamp;       // the last direct-queue submission that named a resource (see metal_common.hh)
struct texture_staging_layout; // how one texture region's bytes sit in staging (see metal_format.hh)
struct metal_stream_job;       // one streaming transfer as its actor owns it (see metal_stream.hh)
class metal_stream_system;     // the ctx.stream tier (see metal_stream.hh)
struct metal_config;           // device creation knobs (see metal_context.hh)
class metal_context;
/// A backend-typed context handle: an sg::context_handle known to point at a metal_context.
/// For code already committed to metal, the backend's own tests above all; a caller drives the abstract sg::context_handle.
using metal_context_handle = std::shared_ptr<metal_context>;
class metal_command_list;
class metal_native_scope;     // foreign code encoding onto an sg list (see metal_native_scope.hh)
struct native_texture_access; // what a native scope declares (see metal_native_scope.hh)
struct native_buffer_access;
class metal_epoch_system;
class metal_direct_queue; // the direct queue's order, held while its head waits for a stream (see metal_direct_queue.hh)
enum class stream_claim : u8; // who waits for a transfer in a resource's streaming order (see metal_stream.hh)
struct metal_stream_place;    // where a transfer stands in its resource's streaming order (see metal_stream.hh)
class metal_swapchain;
class metal_transfer_system;
class metal_software_pool;       // the software walk's pool, which an opted-in package's inline traces read
class metal_staging_ring;        // CPU-visible bytes an inline transfer stages through (see metal_staging_ring.hh)
struct metal_counter_heap_lease; // one MTL4 counter heap while a list holds it (see metal_query.hh)
class metal_query_system;        // the GPU-timestamp tier behind cmd.query (see metal_query.hh)
class metal_residency_set;       // what MTL4 requires instead of useResource (see metal_residency.hh)
class metal_feedback_sink;       // the detachable end of a commit-feedback handler (see metal_feedback.hh)
struct metal_barrier;            // one MTL4 barrier, as the stage pair an encoder takes (see metal_barrier.hh)
class metal_binding_group;
class metal_binding_group_layout;
class metal_pipeline_layout;
class metal_compute_pipeline;
class metal_raster_pipeline;
class metal_staging_binding_group;
struct metal_texture_view_key;     // what a cached texture view is keyed by (see metal_texture_view_cache.hh)
class metal_texture_view_cache;    // MTLTextures for bound texture views (see metal_texture_view_cache.hh)
class metal_sampler_cache;         // MTLSamplerStates for bound sampler values (see metal_sampler_cache.hh)
enum class metal_draw_count_stage; // which of the backend's own draws one of its pipelines is (see metal_draw_count.hh)
class metal_draw_count_system;     // a GPU-written draw count's encoders and command buffers (see metal_draw_count.hh)
struct metal_draw_count_lease;     // the command buffer one such draw runs from (see metal_draw_count.hh)
class metal_offset_gather;         // the backend's strided-word gather (see metal_offset_gather.hh)
struct metal_offset_gather_params;
class metal_buffer;
class metal_texture;
struct metal_resource_access; // cross-list access tracking for one buffer (see metal_resource_access.hh)
class metal_accel_storage;    // an MTLAccelerationStructure plus its tracking (see metal_acceleration_structure.hh)
class metal_blas;
class metal_tlas;
class metal_raytracing_pipeline;
class metal_raytracing_shader_table;
class metal_memory_heap;

/// Backend-typed resource handles.
/// No command-list handle: a list is move-only, held by std::unique_ptr<metal_command_list>.
using metal_buffer_handle = std::shared_ptr<metal_buffer const>;
using metal_texture_handle = std::shared_ptr<metal_texture const>;
using metal_memory_heap_handle = std::shared_ptr<metal_memory_heap const>;
using metal_binding_group_handle = std::shared_ptr<metal_binding_group const>;
using metal_binding_group_layout_handle = std::shared_ptr<metal_binding_group_layout const>;
using metal_pipeline_layout_handle = std::shared_ptr<metal_pipeline_layout const>;
using metal_compute_pipeline_handle = std::shared_ptr<metal_compute_pipeline>;
using metal_raster_pipeline_handle = std::shared_ptr<metal_raster_pipeline>;
using metal_raytracing_pipeline_handle = std::shared_ptr<metal_raytracing_pipeline>;


/// The domain every recording site in the Metal backend is attributed to.
/// It shadows sg's, so a backend message is never mistaken for a portable one.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace sg::backend::metal

namespace sg::backend::metal
{
/// The context as sg sees it, for a header that cannot see metal_context's definition.
/// Defined in metal_buffer.cc, where the context is complete.
[[nodiscard]] sg::context& ctx_base_of(metal_context& ctx);
} // namespace sg::backend::metal

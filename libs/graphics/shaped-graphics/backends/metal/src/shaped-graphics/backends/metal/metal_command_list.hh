#pragma once

// metal-cpp's umbrella Metal.hpp does not include this one, and nothing else in the package does either — so the
// MTL4 acceleration-structure descriptors are unreachable without naming it, unlike every other MTL4 type.
#include <Metal/MTL4AccelerationStructure.hpp>
#include <clean-core/container/small_vector.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/function/unique_function.hh>
#include <clean-core/memory/shared_ptr.hh>
#include <clean-core/thread/async.hh>
#include <clean-core/thread/atomic.hh>
#include <shaped-graphics/backends/metal/fwd.hh>
#include <shaped-graphics/backends/metal/metal_barrier.hh>
#include <shaped-graphics/backends/metal/metal_binding_group.hh>
#include <shaped-graphics/backends/metal/metal_common.hh>
#include <shaped-graphics/backends/metal/metal_draw_count.hh>
#include <shaped-graphics/backends/metal/metal_query.hh>
#include <shaped-graphics/backends/metal/metal_staging_ring.hh>
#include <shaped-graphics/barrier/array_declarations.hh>
#include <shaped-graphics/barrier/command_list_slot.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/command_list/compute.hh> // sg::array_buffer_access, sg::array_texture_access
#include <shaped-graphics/fwd.hh>

/// Metal implementation of sg::command_list.
///
/// One MTL4 command buffer recording into one leased MTL4 command allocator, both handed back to the epoch system at
/// submit — the allocator cannot be reset while a buffer built from it is still executing, which is what makes the
/// epoch rather than the submit the right moment.
///
/// **Bindings reach the GPU through one `MTL4ArgumentTable`**, whose buffer slots are the MSL `[[buffer(n)]]` indices:
/// a binding group at its own `group_index`, inline constants at `k_inline_constants_buffer_index`, and vertex-input
/// slot `n` at `k_vertex_buffer_base_index + n`.
/// MTL4's render encoder has no `setVertexBuffer` and no root constants, so all three arrive the same way — as an
/// address in that table.
class sg::backend::metal::metal_command_list final : public sg::command_list
{
    friend class metal_native_scope;

public:
    metal_command_list(metal_context& ctx,
                       sg::epoch created_in,
                       MTL4::CommandAllocator* allocator,
                       MTL4::CommandBuffer* buffer);
    ~metal_command_list() override;

    [[nodiscard]] MTL4::CommandBuffer* buffer() const { return _buffer; }
    [[nodiscard]] MTL4::CommandAllocator* allocator() const { return _allocator; }

    /// Closes recording, so the buffer may be committed.
    /// Idempotent.
    ///
    /// `will_submit` is false on the drop path, where the buffer is closed only to be thrown away: a resolve recorded
    /// into it would never run, and it would take a staging reservation with it.
    void end_recording(bool will_submit);

    /// One download this list recorded: the copy out of staging, plus what settles when it runs — or when it never
    /// does.
    ///
    /// **The staging bookkeeping is here rather than inside the closure** because it has to happen on both paths.
    /// A dropped list cancels the future and still owes the ring its count and the overflow buffer its release.
    struct pending_download
    {
        cc::unique_function<void()> copy_out; ///< memcpy out of staging and settle `completion`
        cc::shared_async<cc::unit> completion;

        /// A retain on the staging buffer, the ring's or an overflow's, so neither the epoch's release nor a resize of
        /// the ring can free the bytes before the copy out reads them.
        MTL::Buffer* staging_retained = nullptr;

        /// Non-null when the bytes came from the ring: the epoch's copy count, which holds its span until this runs.
        cc::shared_ptr<cc::atomic<int>> ring_copy;

        /// Releases what the copy out borrowed, whether it ran or was cancelled.
        void settle_staging();
    };

    /// One acceleration structure a declare named, kept alive for as long as the recording that names it.
    /// Type-erased owner because sg::blas and sg::tlas share no base, while the tracking lives on the storage both hold.
    struct accel_declare
    {
        std::shared_ptr<void const> owner;
        metal_accel_storage const* storage = nullptr;
    };

    /// This list's slot in every resource's concurrent access tracking.
    [[nodiscard]] sg::command_list_slot slot() const { return _slot; }

    /// The buffers this list declared against, each needing a finalize at submit or a discard at drop.
    [[nodiscard]] cc::span<sg::raw_buffer_handle const> touched_buffers() const { return _touched_buffers; }

    /// The textures this list declared against; the same contract as touched_buffers.
    [[nodiscard]] cc::span<sg::raw_texture_handle const> touched_textures() const { return _touched_textures; }

    /// The acceleration structures this list declared against; the same contract again.
    /// No transfer ever targets one, so unlike the two above these need no stream wait and no pending-transfer query.
    [[nodiscard]] cc::span<accel_declare const> touched_accels() const { return _touched_accels; }

    /// The copy-outs this list's downloads are waiting on, handed to the submit that will run them.
    /// Moved out, so the list keeps none afterwards.
    [[nodiscard]] cc::vector<pending_download> take_pending_downloads() { return cc::move(_pending_downloads); }

    /// Undoes everything a list that will never run left behind: the per-slot access state on every resource it
    /// declared against, and its downloads, cancelled rather than left unsettled.
    /// Shared by `drop_command_list` and the destructor's rescue path, which is what keeps the two from drifting.
    void abandon_recording();

    /// Hands the allocator and the buffer over; the list owns neither afterwards.
    /// Called by the context once it has taken responsibility for them, whether the list is submitted or dropped.
    void release_ownership();

    /// Hands the argument table over, or null if this list never bound anything.
    /// The GPU reads it while the command buffer runs, so a submitted list's table goes back with the epoch and a
    /// dropped one's goes back at once.
    [[nodiscard]] MTL4::ArgumentTable* take_argument_table()
    {
        auto* const table = _argument_table;
        _argument_table = nullptr;
        return table;
    }

    /// How many barriers this list has emitted so far.
    ///
    /// **This is a test seam, not a statistic.** Whether an op emits a barrier is the whole of what the hazard
    /// tracking decides, and nothing else observes it: a redundant barrier is correct and silent, and only its cost
    /// says it was there.
    /// A backend type, so this adds nothing to sg's API.
    [[nodiscard]] i64 barriers_emitted() const { return _barriers_emitted; }

    /// How many times a render pass has been closed and opened again to carry a barrier it could not name.
    ///
    /// The other half of the same test seam: a reopen is what orders a fragment-stage write against a later draw, and
    /// a run that produced the right pixels without one got them by timing rather than by ordering.
    [[nodiscard]] i64 pass_reopens() const { return _pass_reopens; }

private:
    void transition_texture_layout(raw_texture_handle texture,
                                   texture_layout layout,
                                   cc::optional<subresource_range> const& range) override;

    void upload_bytes_to_buffer(raw_buffer_handle buffer, cc::span<byte const> data, isize offset_in_bytes) override;
    void upload_bytes_to_texture(raw_texture_handle texture,
                                 cc::span<byte const> pixels,
                                 subresource_index const& subresource,
                                 texture_region const& region) override;
    [[nodiscard]] bytes_future download_bytes_from_buffer(raw_buffer_handle buffer,
                                                          isize offset_in_bytes,
                                                          isize size_in_bytes) override;
    [[nodiscard]] bytes_future download_bytes_from_texture(raw_texture_handle texture,
                                                           subresource_index const& subresource,
                                                           texture_region const& region) override;
    void copy_buffer_region(raw_buffer_handle src,
                            raw_buffer_handle dst,
                            isize src_offset_in_bytes,
                            isize dst_offset_in_bytes,
                            isize size_in_bytes) override;

    void copy_buffer_to_texture(raw_buffer_handle src,
                                isize src_offset_in_bytes,
                                isize src_row_pitch_in_bytes,
                                raw_texture_handle dst,
                                subresource_index const& subresource,
                                texture_region const& region) override;
    void copy_texture_to_texture(raw_texture_handle src,
                                 subresource_index const& src_subresource,
                                 texture_region const& region,
                                 raw_texture_handle dst,
                                 subresource_index const& dst_subresource,
                                 tg::pos3i dst_offset) override;
    void copy_texture_to_buffer(raw_texture_handle src,
                                subresource_index const& subresource,
                                texture_region const& region,
                                raw_buffer_handle dst,
                                isize dst_offset_in_bytes,
                                isize dst_row_pitch_in_bytes) override;

    // fillBuffer writes one byte, so a word of four equal bytes is native and any other takes sg::command_list's upload.
    void copy_fill_buffer(raw_buffer_handle const& dst, isize offset_in_bytes, isize size_in_bytes, u32 value) override;

    // Debug groups on the command buffer, between encoders; inside a rendering scope they record nothing, since the
    // scope's encoder may close and reopen under them.
    void debug_marker_begin(cc::string_view name, bool inside_rendering) override;
    void debug_marker_end(bool inside_rendering) override;
    void debug_marker_insert(cc::string_view name, bool inside_rendering) override;

    void compute_bind_pipeline(compute_pipeline const& pipeline) override;
    void compute_bind_group(int group_index, binding_group const& group) override;
    void compute_dispatch(int x, int y, int z) override;
    void compute_dispatch_indirect(raw_buffer_handle const& args, isize offset_in_bytes) override;
    void compute_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) override;
    [[nodiscard]] u32 compute_declare_array_buffer_access(cc::string_view binding_name,
                                                          cc::span<array_buffer_access const> elements) override;
    [[nodiscard]] u32 compute_declare_array_texture_access(cc::string_view binding_name,
                                                           cc::span<array_texture_access const> elements) override;
    void withdraw_array_declaration(u32 id) override;

    void raster_begin_rendering(rendering_info const& info) override;
    void raster_end_rendering() override;
    void raster_bind_pipeline(raster_pipeline const& pipeline) override;
    void raster_bind_group(int group_index, binding_group const& group) override;
    void raster_bind_vertex_buffers(int first_slot, cc::span<vertex_buffer_view const> views) override;
    void raster_bind_index_buffer(index_buffer_view const& view) override;
    [[nodiscard]] u32 raster_declare_array_buffer_access(cc::string_view binding_name,
                                                         cc::span<array_buffer_access const> elements) override;
    [[nodiscard]] u32 raster_declare_array_texture_access(cc::string_view binding_name,
                                                          cc::span<array_texture_access const> elements) override;
    void raster_set_viewport(viewport const& vp) override;
    void raster_set_scissor(tg::aabb2i const& rect) override;
    void raster_set_viewports(cc::span<viewport const> viewports) override;
    void raster_set_scissors(cc::span<tg::aabb2i const> rects) override;
    void raster_set_stencil_reference(u32 reference) override;
    void raster_set_blend_constants(tg::vec4f constants) override;
    void raster_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) override;
    void raster_draw(draw_config const& config) override;
    // metal builds no mesh-shaded pipeline yet, so none is ever bound to draw
    void raster_draw_mesh_tasks(int x, int y, int z) override;
    void raster_draw_mesh_tasks_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count) override;
    void raster_draw_geometry_polyfilled(sg::impl::mesh_polyfill_state const& polyfill,
                                         sg::impl::geometry_polyfill_draw const& draw) override;
    void raster_draw_geometry_meshed(sg::impl::geometry_polyfill_draw const& draw) override;
    // What an indexed draw over a strip finds at sg_geometry_strip: the windows the strip scan writes first, outside the
    // pass, which `reader` then reads; every other draw finds its own values there, which nothing reads.
    void bind_geometry_strip(sg::impl::geometry_polyfill_draw const& draw,
                             u64 draw_address,
                             sg::pipeline_stage_flag reader);
    void raster_draw_tessellation_polyfilled(sg::impl::tessellation_polyfill_state const& polyfill,
                                             sg::impl::geometry_polyfill_draw const& draw) override;
    void raster_draw_indexed(draw_indexed_config const& config) override;
    void raster_draw_indexed_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count) override;
    // In metal_draw_count.cc, beside the encoders and command buffers it runs from.
    void raster_draw_indexed_indirect_count(raw_buffer_handle const& args,
                                            isize offset_in_bytes,
                                            raw_buffer_handle const& count,
                                            isize count_offset_in_bytes,
                                            isize max_count) override;
    void raster_prepare_group(raster_pipeline const& pipeline, int group_index, binding_group const& group) override;
    void raster_prepare_buffer(raw_buffer_handle const& buffer, pipeline_stage_flags stages, access_flags access) override;

    [[nodiscard]] bool raytracing_is_supported() const override;
    [[nodiscard]] blas_handle raytracing_build_blas_triangles(cc::span<blas_triangles const> geometries,
                                                              accel_build_flags flags,
                                                              int hit_record_stride,
                                                              allocation_info const& storage) override;
    [[nodiscard]] micromap_handle raytracing_build_micromap(micromap_triangles const& triangles,
                                                            allocation_info const& storage) override;
    [[nodiscard]] blas_handle raytracing_build_blas_aabbs(cc::span<blas_aabbs const> geometries,
                                                          accel_build_flags flags,
                                                          int hit_record_stride,
                                                          allocation_info const& storage) override;
    void raytracing_refit_blas_triangles(sg::blas const& target, cc::span<blas_triangles const> geometries) override;
    void raytracing_refit_blas_aabbs(sg::blas const& target, cc::span<blas_aabbs const> geometries) override;
    [[nodiscard]] raw_buffer_handle raytracing_write_compacted_sizes(cc::span<sg::blas_handle const> built) override;
    [[nodiscard]] blas_handle raytracing_compact_blas(sg::blas const& source,
                                                      isize size_in_bytes,
                                                      allocation_info const& storage) override;
    [[nodiscard]] tlas_handle raytracing_build_tlas(cc::span<tlas_instance const> instances,
                                                    accel_build_flags flags,
                                                    lifetime_scope scope) override;
    [[nodiscard]] tlas_handle raytracing_build_written_tlas(cc::span<tlas_instance const> instances,
                                                            gpu_tlas_instances const& written,
                                                            accel_build_flags flags,
                                                            lifetime_scope scope) override;
    [[nodiscard]] tlas_handle raytracing_build_written_transient_tlas(cc::span<tlas_instance_ref const> instances,
                                                                      gpu_tlas_instances const& written,
                                                                      accel_build_flags flags) override;
    void raytracing_bind_pipeline(raytracing_pipeline const& pipeline) override;
    void raytracing_bind_group(int group_index, binding_group const& group) override;
    void raytracing_dispatch_rays(raytracing_shader_table const& table,
                                  raygen_index raygen,
                                  int width,
                                  int height,
                                  int depth) override;

    [[nodiscard]] bool query_timestamps_supported() const override;
    [[nodiscard]] gpu_timestamp query_record_gpu_timestamp() override;

    /// Resolves every leased counter heap into the download ring and starts one readback per heap.
    /// Called from end_recording, after the last encoder closed: a resolve is a command-buffer-level call, and it has
    /// to follow everything it measures.
    void finalize_queries_before_close();

    /// Hands every leased heap back unresolved.
    /// A dropped list never runs, so each handle keeps its invalid future — which is what "never ready" means for a
    /// timestamp whose list was dropped.
    void release_queries_on_drop();

    /// The encoder every copy and dispatch records into, opened on first use.
    ///
    /// **Metal 4 has no blit encoder.** Its compute encoder carries `copyFromBuffer`, `copyFromTexture` and
    /// `fillBuffer` alongside dispatch, where dx12 and vulkan each have a distinct copy path — so one encoder serves
    /// both, and a barrier on it may name `MTLStageBlit` and `MTLStageDispatch` alike.
    [[nodiscard]] MTL4::ComputeCommandEncoder* compute_encoder();

    /// Closes the open encoder, if any.
    /// A render pass needs the compute one closed first.
    void end_encoder();

    /// The render encoder of the open rendering scope; null outside one, and while the scope is suspended.
    [[nodiscard]] MTL4::RenderCommandEncoder* render_encoder() const { return _render_encoder; }

    /// Declares every bound group's views at an op of `stages`, as `footprint` says the code touches them — the shape
    /// a draw and a dispatch share.
    /// It does not flush: the op does, once, after adding whatever else it reads.
    void declare_bound_groups(pipeline_stage_flags stages, sg::impl::pipeline_footprint const* footprint);

    /// Binds the recording epoch's debug window at its slot, for a compute or raster pipeline about to run.
    /// Every op that runs with it bound declares it, as a bound group's members are declared.
    void bind_debug_window(sg::impl::pipeline_footprint const& footprint);

    /// Binds sg's pool and the bound groups' roots where the bound layout traces in software, for the op about to run.
    void bind_software_trace();

    /// Forget which group each slot binds, at the start and end of a rendering scope and of the recording.
    /// The groups stay retained by `_bound_keep_alive`; only the slots are cleared, and that ends no array declaration.
    void clear_bound_groups();

    /// Meet one bind point's live array declarations with the bound groups' arrays, and declare what
    /// sg::impl::array_declaration_book::apply decides.
    ///
    /// An array binding is the one thing an op cannot infer, so this is the caller's declaration being applied
    /// rather than a derived one, met with what `footprint` says the code does.
    /// `pipeline` is the bound pipeline, which a mismatch is logged against.
    void declare_array_accesses(sg::impl::pipeline_footprint const* footprint,
                                void const* pipeline,
                                sg::pipeline_stage_flags op_stages,
                                sg::impl::array_declaration_book& book);

    /// Patch the inline-constants shadow, for whichever pipeline kind is bound.
    ///
    /// **Metal has neither root constants nor push constants**, so the block is an ordinary buffer — the same thing
    /// WebGPU's backend faces, and the same answer it gives: the host keeps the block, and a dispatch or draw is what
    /// places it.
    /// Setting alone therefore touches no GPU memory.
    void set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset);

    /// Stage the inline-constants block if it changed, and bind its address into the argument table.
    ///
    /// Called from the dispatch and draw paths rather than from the setter, because an unchanged block binds again at
    /// the address it already has — which is what keeps a list that sets the same constants for every draw at one
    /// staged block rather than one per draw.
    void place_inline_constants();

    /// Reset the shadow when a pipeline of a different layout is bound, and keep it when the layout is the same.
    /// Call it before `_bound_layout` is reassigned; it compares against the old one.
    void rebind_inline_constants(metal_pipeline_layout const* layout);

    /// Sets the layout's bound samplers into the argument table, on every pipeline bind.
    void bind_layout_samplers(metal_pipeline_layout const* layout);

    /// Declare what a draw reads: the bound groups' resources, the vertex buffers, and an indexed draw's index buffer.
    void declare_raster_draw(bool indexed);

    /// Open a render encoder over `_scope_info`.
    ///
    /// `force_load` keeps every attachment's contents instead of honouring its `target_op` — what a reopened pass
    /// needs, since the clear or discard the caller asked for already happened when the scope opened.
    void open_render_encoder(bool force_load);

    /// Close the open render pass, and leave it closed until a draw needs it again: the scope stays open, suspended.
    /// Counts the split, names `cause` in its warning, and bumps `pass_reopens`.
    ///
    /// Two things need it.
    /// A copy, because Metal has one encoder open at a time and a copy is recorded on the compute encoder.
    /// And a fragment-stage producer ordered against a later draw, for which it is the only way: a render encoder's
    /// `barrierAfterEncoderStages` refuses `MTLStageFragment` as its source, so a shader write in one draw cannot be
    /// named as what the next draw waits on — and a barrier clamped down to the vertex stage orders nothing that
    /// matters.
    /// The encoder boundary carries it instead: the closing encoder publishes with `barrierAfterStages` and the new
    /// one waits with `barrierAfterQueueStages`, which is the pair every encoder boundary here already uses.
    /// vulkan does the same thing for the same reason.
    ///
    /// Only a draw resumes, so several copies in a row cost one split rather than one each.
    void suspend_render_encoder(cc::string_view cause, split_remedy remedy = split_remedy::record_outside_scope);

    /// Reopens a suspended pass over the same targets: the attachments reload rather than reclear, and the encoder
    /// state the scope set is replayed.
    /// A no-op unless suspended.
    void resume_render_encoder();

    /// Inside a rendering scope, whether its encoder is open or suspended.
    [[nodiscard]] bool in_rendering_scope() const { return _render_encoder != nullptr || _render_suspended; }

    /// Write a group's argument-buffer address into the table and remember what it names.
    /// Shared by the compute and raster bind paths, which differ only in which encoder is open.
    void bind_group_to_table(int group_index, binding_group const& group);

    /// Declare `access` on `buffer` for the op about to be recorded, and remember it for the finalize at submit.
    /// A write to an array member counts toward `_member_writes`.
    /// `from_array_application` makes the buffer one, and the result says whether the op already held a write of it.
    sg::impl::member_track declare_buffer(raw_buffer_handle const& buffer,
                                          pipeline_stage_flags stages,
                                          access_flags access,
                                          bool from_array_application = false);

    /// The texture twin of declare_buffer.
    /// A texture carries no layout here, so the two differ only in which list the resource is remembered on.
    sg::impl::member_track declare_texture(raw_texture_handle const& texture,
                                           pipeline_stage_flags stages,
                                           access_flags access,
                                           bool from_array_application = false);

    /// The acceleration-structure twin, for an AS build and for a trace against a bound TLAS.
    /// `owner` keeps the structure alive and is type-erased because sg::blas and sg::tlas share no base, while the
    /// tracking itself lives on the storage they both hold.
    void declare_accel(std::shared_ptr<void const> owner,
                       metal_accel_storage const& storage,
                       pipeline_stage_flags stages,
                       access_flags access);

    /// Take ownership of a staging reservation that got a buffer of its own, making it resident and freeing it with
    /// the epoch.
    /// A no-op for a reservation that came out of the ring.
    void adopt_overflow_staging(metal_staging_ring::reservation const& staging);

    /// Writes the hit-group offset of each record `written` holds into `offsets`, from element `first` on, in one dispatch.
    void gather_hit_group_offsets(gpu_tlas_instances const& written, raw_buffer_handle const& offsets, isize first);

    /// Size an acceleration structure from its descriptor, mint it, and declare it resident.
    /// The three sizes come back through the out-params because Metal answers all of them in one query.
    [[nodiscard]] MTL::AccelerationStructure* build_accel_common(MTL4::AccelerationStructureDescriptor* descriptor,
                                                                 isize& out_size,
                                                                 isize& out_build_scratch,
                                                                 isize& out_update_scratch,
                                                                 allocation_info const& storage = {});

    /// The half a triangle BLAS and a procedural one share, once their geometry descriptors are built.
    [[nodiscard]] blas_handle build_blas_common(MTL4::PrimitiveAccelerationStructureDescriptor* descriptor,
                                                cc::span<raw_buffer_handle const> input_buffers,
                                                accel_build_flags flags,
                                                int geometry_count,
                                                allocation_info const& storage);

    /// The refit twin, in place, with transient refit scratch and no size query.
    void refit_blas_common(sg::blas const& target,
                           MTL4::PrimitiveAccelerationStructureDescriptor* descriptor,
                           cc::span<raw_buffer_handle const> input_buffers);

    /// What a trace against `bound` reads: its structure, and each BLAS under it that a refit may rewrite.
    void declare_traced(tlas_handle const& bound, pipeline_stage_flags stages);

    /// A retain on an overflow download's staging buffer, or null for a reservation inside the ring.
    [[nodiscard]] static MTL::Buffer* retain_download_staging(metal_staging_ring::reservation const& staging);

    /// The open epoch's copy count for a download staged inside the ring, or null for an overflow reservation.
    [[nodiscard]] cc::shared_ptr<cc::atomic<int>> account_download_staging(metal_staging_ring::reservation const& staging);

    /// The two ends of a native scope (metal_native_scope.hh): opening flushes the declares and closes the encoder
    /// behind an update of the context's scope fence; closing makes the next encoder wait for that fence.
    /// No sg encoder may open in between, since it would not wait for the foreign work.
    void enter_native_scope();
    void leave_native_scope()
    {
        _native_scope_open = false;
        _wait_for_native_fence = true;
    }

    /// Emit the barriers every buffer declared since the last flush needs, then clear the declares.
    /// Called immediately before the op those declares were for.
    void flush_barriers();

    /// The argument table every bound group is written into, created on first use.
    ///
    /// **MTL4 binds through a table rather than per-encoder setters.** One table serves this list, and a group bound
    /// at slot N writes its argument buffer's address into buffer-binding N — which is what makes sg's group_index the
    /// MSL `[[buffer(N)]]` index directly.
    [[nodiscard]] MTL4::ArgumentTable* argument_table();

    metal_context& _metal_context;
    MTL4::CommandAllocator* _allocator = nullptr;
    MTL4::CommandBuffer* _buffer = nullptr;
    MTL4::ComputeCommandEncoder* _encoder = nullptr;
    sg::command_list_slot _slot = sg::command_list_slot::invalid;
    bool _is_recording = true;

    /// Every buffer this list declared against, held so the resource outlives the recording that names it.
    cc::vector<sg::raw_buffer_handle> _touched_buffers;

    /// The buffers with a declare awaiting the next flush.
    /// A subset of `_touched_buffers`, cleared per op.
    cc::vector<sg::raw_buffer_handle> _pending_buffers;

    cc::vector<sg::raw_texture_handle> _touched_textures;
    cc::vector<sg::raw_texture_handle> _pending_textures;

    cc::vector<accel_declare> _touched_accels;
    cc::vector<accel_declare> _pending_accels;

    MTL4::ArgumentTable* _argument_table = nullptr;
    MTL4::RenderCommandEncoder* _render_encoder = nullptr;

    /// A native scope closed since the last encoder opened, so the next one waits for the context's scope fence.
    bool _wait_for_native_fence = false;

    /// A native scope is open on this list, so no sg encoder may open until it closes.
    bool _native_scope_open = false;

    /// A rendering scope whose encoder a copy or a barrier closed, and no draw has reopened yet.
    bool _render_suspended = false;

    /// What closed the open scope's encoder, and what to do about it, named when its next draw reopens it.
    cc::string_view _render_split_cause;
    split_remedy _render_split_remedy = split_remedy::record_outside_scope;

    /// Draws recorded on the open render encoder since it opened.
    /// None means every fragment-stage write is in an earlier encoder, which the boundary pair already ordered.
    isize _draws_in_render_encoder = 0;

    /// What the open render encoder's GPU-counted draws run from, each over the one before; empty until the first.
    metal_draw_count_lease _encoder_draw_commands;

    /// The pipeline of the open rendering scope, for the primitive type a draw is issued with.
    metal_raster_pipeline const* _bound_raster = nullptr;

    /// The pipeline currently bound, for the workgroup size a thread-count dispatch divides by.
    metal_compute_pipeline const* _bound_compute = nullptr;

    /// The open rendering scope's depth-stencil target format, `undefined` for none.
    /// What a bound pipeline's own `depth_stencil_format` is checked against, since MTL4 builds the pipeline without
    /// it and would otherwise never notice a mismatch.
    sg::pixel_format _scope_depth_stencil_format = sg::pixel_format::undefined;

    /// The open rendering scope's targets, kept so the pass can be reopened around a barrier the encoder cannot name.
    /// A value type holding handles, so the copy keeps its own targets alive for as long as the scope lasts.
    sg::rendering_info _scope_info;

    /// The scope's current encoder state, replayed onto the encoder a reopen opens.
    ///
    /// **The current values rather than the scope's initial ones**: a caller that moved the viewport mid-pass has to
    /// find it where it left it, and a new encoder starts at Metal's defaults rather than at the old one's state.
    /// The first `_scope_viewport_count` and `_scope_scissor_count` entries are live; one viewport is a count of 1.
    MTL::Viewport _scope_viewports[sg::max_viewports] = {};
    MTL::ScissorRect _scope_scissors[sg::max_viewports] = {};
    isize _scope_viewport_count = 1;
    isize _scope_scissor_count = 1;

    void apply_scope_viewports();
    void apply_scope_scissors();

    /// The open rendering scope's pixel extent, which every scissor is clamped to.
    tg::vec2i _scope_size = {};
    cc::optional<u32> _scope_stencil_reference;
    cc::optional<tg::vec4f> _scope_blend_constants;

    /// The vertex buffer bound at each input slot, in slot order and with a null for a slot nothing bound.
    /// Held so a draw can declare `vertex_read` on them — the address itself lives in the argument table.
    cc::small_vector<sg::raw_buffer_handle, sg::max_vertex_buffers> _bound_vertex_buffers;
    /// Each bound vertex buffer's address, its view's offset folded in, which a polyfilled geometry stage reads.
    cc::small_vector<u64, sg::max_vertex_buffers> _bound_vertex_addresses;

    /// The bound index buffer, and what `drawIndexedPrimitives` needs of it.
    ///
    /// An index buffer is passed by GPU address per draw here rather than bound once, so the view's own offset is
    /// folded into `_index_address` and the draw adds only its first-index.
    sg::raw_buffer_handle _bound_index_buffer;
    u64 _index_address = 0;
    isize _index_size_in_bytes = 0; ///< bytes left from `_index_address` to the end of the view
    sg::index_format _index_format = sg::index_format::uint16;

    /// The view's own offset, which with the draw's first index is what `sg::index_buffer_offset_alignment` binds on.
    /// Every backend carries this check.
    isize _index_view_offset_in_bytes = 0;

    /// The CPU-side image of the bound layout's inline-constants block, sized by the layout and zeroed on a rebind.
    ///
    /// A partial update writes into this and the next dispatch or draw stages the whole block, because there is
    /// nothing to patch in place: what the GPU reads is a staging span already handed over.
    cc::vector<byte> _inline_constants;
    bool _inline_constants_dirty = false;  ///< the shadow has changed since it was last staged
    bool _inline_constants_placed = false; ///< an address for this layout's block is in the argument table

    /// The layout of whichever pipeline was bound last, and what every group bound after it is checked against.
    /// One member for all three kinds: a bind replaces it, which is the same rule the encoders follow.
    metal_pipeline_layout const* _bound_layout = nullptr;
    /// The window `bind_debug_window` bound, until a ray-tracing pipeline replaces what is bound.
    raw_buffer_handle _bound_debug_window;

    /// The ray-tracing pipeline a dispatch_rays must have had its table built for.
    /// Nothing is bound to an encoder at bind time: which compute state runs is decided by the raygen the dispatch
    /// names, so this is the check rather than the binding.
    metal_raytracing_pipeline const* _bound_raytracing = nullptr;

    /// Per slot, the group bound there, read through at every op rather than copied at every bind.
    /// Rebinding a slot replaces it, so what a dispatch declares is exactly what is bound when it runs.
    metal_binding_group const* _bound_groups[sg::max_binding_groups] = {};

    /// Every group bound, retained until the list is consumed, as dx12 and vulkan retain theirs.
    /// That keeps each slot's pointer valid, and makes a group's address its identity for the whole list: a transient
    /// group freed while the list records could otherwise leave its address to a new one, which the array
    /// applications key on.
    cc::vector<std::shared_ptr<void const>> _bound_keep_alive;

    /// The live array declarations of the compute bind point, which ray tracing shares, in force until withdrawn.
    sg::impl::array_declaration_book _compute_arrays;

    /// The same for draws, kept apart as dx12 and vulkan keep theirs, and ended when the scope closes.
    sg::impl::array_declaration_book _raster_arrays;

    /// How many accesses this list declared into the write bucket of an array member, which ends every current application.
    u64 _member_writes = 0;

    /// Armed by an op whose arrays were skipped, and checked by the next flush_barriers.
    sg::impl::array_skip_guard _skip_guard;

    /// The bound arrays of the op being recorded, kept to reuse their storage.
    cc::vector<sg::impl::array_site<metal_binding_group::array_binding>> _array_sites;

    /// Counted for `barriers_emitted`, incremented where a barrier actually reaches an encoder.
    /// A pass reopen counts as one too: it is the barrier, for a dependency the encoder cannot name.
    i64 _barriers_emitted = 0;

    /// Counted for `pass_reopens`, incremented once per reopen.
    i64 _pass_reopens = 0;

    /// One per download recorded: copies the bytes out of the staging ring and settles the future.
    ///
    /// **Run when the commit completes, not when the epoch retires.**
    /// A drain waits for the GPU without advancing, and an open epoch's payload never runs — so a
    /// deferral onto the epoch would leave every download in an unadvanced frame unsettled forever.
    cc::vector<pending_download> _pending_downloads;

    /// The counter heaps this list holds while recording, in lease order.
    /// Returned at submit through the epoch that resolved them, or straight back on a drop.
    cc::vector<cc::unique_ptr<metal_counter_heap_lease>> _leased_counter_heaps;

    /// Index into `_leased_counter_heaps` of the one still handing out slots, or -1 before the first timestamp.
    int _active_timestamp_lease = -1;
};

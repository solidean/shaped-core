#pragma once

#include <clean-core/container/fixed_vector.hh>
#include <clean-core/container/set.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <shaped-graphics/backends/dx12/dx12_common.hh>
#include <shaped-graphics/backends/dx12/dx12_cpu_descriptor_heap.hh>
#include <shaped-graphics/backends/dx12/dx12_download_inline.hh>
#include <shaped-graphics/backends/dx12/dx12_query.hh>
#include <shaped-graphics/backends/dx12/fwd.hh>
#include <shaped-graphics/barrier/array_declarations.hh>
#include <shaped-graphics/barrier/command_list_slot.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/resource/subresource.hh>

/// DirectX 12 implementation of sg::command_list.
/// Owns its allocator and graphics command list, and is handed out already recording.
/// Buffer and texture transfers stage through the context's inline upload/download systems.
/// Downloads accumulate here token-less and are enqueued when the list is submitted.
class sg::backend::dx12::dx12_command_list final : public sg::command_list
{
public:
    // Defined in the .cc: the sg::command_list base needs dx12_context complete to upcast it to sg::context.
    dx12_command_list(dx12_context& ctx,
                      sg::epoch created_in,
                      sg::command_list_slot slot,
                      D3D12_COMMAND_LIST_TYPE queue,
                      ComPtr<ID3D12CommandAllocator> allocator,
                      ComPtr<ID3D12GraphicsCommandList> list);

    // Auto-drops, with a warning, a list left neither submitted nor dropped.
    // The explicit path is submit_dx12_command_list / drop_dx12_command_list, and this is a no-op once either has run.
    ~dx12_command_list() override;

    /// The access-tracking slot this list holds for its lifetime: it keys the list's private access-state entry in every resource it touches, so concurrent lists never share state.
    [[nodiscard]] sg::command_list_slot slot() const { return _slot; }

    /// Record the barriers collected since the last flush in one `Barrier` call, then clear the pending set.
    /// Those are all the buffer and texture hazards an operation's bound/touched resources implied.
    /// Called just before every GPU op that consumes them, and by nothing else — submit asserts the pending sets are
    /// empty, since its own entry barriers go into the pre-list rather than through here.
    void flush_barriers();

    /// Transition the whole of `texture` to `layout` and record the barrier immediately — declare plus flush.
    /// The new layout becomes the texture's current state when this list submits.
    /// Used by the swapchain to hand a back buffer to Present (sg::texture_layout::present).
    /// The transition is computed from the texture's tracked layout, so it composes with whatever the frame's render pass left it in.
    void transition_texture_to(dx12_texture_handle const& texture, sg::texture_layout layout);

    /// Drop what this list believes it has bound — pipeline, groups, footprint, and the raster scope's vertex and index buffers.
    ///
    /// For after foreign code recorded onto the native list (see dx12_native_scope): it may have set its own
    /// descriptor heaps, root signature and pipeline.
    /// sg never rebinds by itself, so the caller must bind a pipeline again before the next draw or dispatch — one
    /// that does not asserts.
    /// Touches no GPU state itself — the rebind does.
    void forget_bind_state();

    /// Resolve every leased query heap into one transient buffer and start one inline readback per heap, filling each heap's shared future in place.
    /// Records GPU work, so it must run before Close; submit drives it under the submission lock.
    /// A no-op for a list that recorded no queries.
    void finalize_queries_before_close();

    dx12_context& _ctx;             // creating context — outlives this list
    sg::command_list_slot _slot;    // released to the context's slot allocator on submit/drop
    bool _consumed = false;         // set by submit/drop; gates the destructor's auto-drop
    D3D12_COMMAND_LIST_TYPE _queue; // queue the allocator/list belong to — routes them back to the pool
    ComPtr<ID3D12CommandAllocator> _allocator;
    ComPtr<ID3D12GraphicsCommandList> _list;

    // The list executed AHEAD of _list in the same ExecuteCommandLists call, carrying the entry barriers that take
    // each touched resource from what it is really in to what this list's first use of it needs.
    //
    // **Null until something needs it**, since a command list plus its allocator is not free and most submits carry
    // no entry barrier at all.
    // dx12_context::acquire_pre_list is the only thing that creates it, and non-null is exactly the condition for
    // executing it — so emptiness is a property of this list rather than of whatever the caller happened to compute.
    ComPtr<ID3D12CommandAllocator> _pre_allocator;
    ComPtr<ID3D12GraphicsCommandList> _pre_list;

    // Deferred readback copies recorded into this list, stamped with the submission token and handed to the download system at submit.
    cc::vector<dx12_download_copy_job> _pending_downloads;

    // Query heaps leased by this list while recording; empty for a list with no queries.
    // Slots are bump-allocated from the active lease.
    // finalize_queries_before_close resolves + reads them back at submit and returns them to the query system; a drop returns them unresolved.
    cc::vector<cc::unique_ptr<dx12_query_heap_lease>> _leased_query_heaps;

    // Index into _leased_query_heaps of the current timestamp heap; -1 means none, or all full.
    // A new heap is leased on demand when this is -1 or the active one is full.
    // One slot per query type — timestamp only, for now.
    int _active_timestamp_lease = -1;

    // Resources whose access has been declared for the *next* GPU op but not yet flushed; empty between ops.
    // track_*_access appends a resource here only on its first binding to the op, so each appears at most once.
    // flush_barriers() flushes each to merge its declares into one barrier, then clears these.
    cc::vector<dx12_buffer_handle> _pending_barrier_buffers;
    cc::vector<dx12_texture_handle> _pending_barrier_textures;

    // Barriers collected for the *next* GPU op; empty between ops.
    // flush_barriers() flushes the pending-barrier resources above into these, then records the whole batch in one Barrier call just before the op.
    // Public so the context can assert at submit that every declared access was flushed by its op.
    cc::vector<D3D12_BUFFER_BARRIER> _pending_buffer_barriers;

    // Buffers of an array a dispatch or draw declared nothing for, whose barriers this op folds into one global barrier.
    // Their tracked state still moves per buffer; only the emission is shared.
    cc::set<dx12_buffer const*> _global_barrier_buffers;
    cc::vector<D3D12_TEXTURE_BARRIER> _pending_texture_barriers;

    // Buffers this list has touched: their slots are finalized at submit/drop, and each gets the reverse async-upload stamp at submit.
    cc::vector<dx12_buffer_handle> _touched_buffers;

    // The buffers this list writes, a subset of the touched ones, which alone owe a download wait.
    // Only a write conflicts with a buffer's readback still in flight; a touched texture owes one whatever this list does to it.
    cc::vector<dx12_buffer_handle> _written_buffers;

    /// Folds every transfer this list must wait for into _required_copy_waits and _required_download_waits.
    /// Called at submit, before the submission lock: a transfer enqueued after an access was recorded is still waited on.
    void fold_transfer_waits();

    // Compute bind state, both reset on compute_bind_pipeline.
    // The bound pipeline layout supplies each slot's root-parameter indices.
    // One bound group per slot, indexed by `set` and sized to the layout's group count, whose views are declared at dispatch.
    dx12_pipeline_layout const* _bound_pipeline_layout = nullptr;
    cc::vector<dx12_binding_group const*> _bound_groups;
    // The bound compute or raytracing pipeline's footprint, which the dispatch declares its groups' accesses from.
    // The pipeline itself is kept alive by keep_bound.
    sg::impl::pipeline_footprint const* _bound_footprint = nullptr;
    void const* _bound_footprint_owner = nullptr; // the pipeline, which a footprint mismatch is logged against

    /// What was bound, held until the list is consumed: a group or pipeline dropped between its bind and the draw that reads it must still be there.
    cc::vector<std::shared_ptr<void const>> _bound_keep_alive;

    void keep_bound(std::shared_ptr<void const> object)
    {
        if (object != nullptr && (_bound_keep_alive.empty() || _bound_keep_alive.back() != object))
            _bound_keep_alive.push_back(cc::move(object));
    }

    // The live array declarations of the compute bind point, which ray tracing shares, in force until withdrawn.
    // Met at every dispatch and trace by the bound groups' array_bindings; an array the code indexes and none names is logged and covered whole.
    sg::impl::array_declaration_book _compute_arrays;

    // How many accesses this list tracked into the write bucket of an array member, which ends every current application.
    u64 _member_writes = 0;

    // Armed by an op whose arrays were skipped, and checked by the next flush_barriers.
    sg::impl::array_skip_guard _skip_guard;

    // The bound arrays of the op being recorded, kept to reuse their storage.
    cc::vector<sg::impl::array_site<dx12_array_binding>> _array_sites;

    // Textures this list has touched, so their per-list subresource slots are finalized at submit/drop.
    // A texture finalize can return revert barriers — transitions back to its entry layout on a non-final submit — emitted before Close.
    // Buffers have none.
    cc::vector<dx12_texture_handle> _touched_textures;

    // Raster rendering-scope state; at most one scope is open at a time, since begin/end are balanced.
    bool _in_render_pass = false;

    /// The RTV / DSV slots this list owns, grown to the most targets any of its scopes bound and freed with the list.
    ///
    /// **Every scope overwrites them, and nothing waits for the GPU before they are freed.**
    /// D3D12 reads a CPU descriptor when OMSetRenderTargets or Clear*View records it, so a slot is free for reuse as
    /// soon as the call that took it returns — tests/backends/dx12-rtv-record-time-test.cc pins that on the device.
    cc::fixed_vector<cpu_descriptor_slot, sg::max_color_targets> _rtv_slots;
    cpu_descriptor_slot _dsv_slot = cpu_descriptor_slot::invalid;

    /// The CPU-only UAV slot a fill or a clear writes its view into, taken at the first and freed with the list.
    /// Reused by every clear, since D3D12 reads it when ClearUnorderedAccessView* records, as it reads an RTV.
    cpu_descriptor_slot _uav_clear_slot = cpu_descriptor_slot::invalid;

    /// Whether the shader-visible heaps are set on this list, which a clear needs as a bind does.
    bool _descriptor_heaps_set = false;

    /// Writes `desc` over `resource` into the CPU-only slot and into a transient shader-visible one, the pair
    /// ClearUnorderedAccessView* takes, and sets the heaps if nothing set them yet.
    struct uav_clear_handles
    {
        D3D12_GPU_DESCRIPTOR_HANDLE gpu = {};
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = {};
    };
    [[nodiscard]] uav_clear_handles write_uav_clear_view(ID3D12Resource* resource,
                                                         D3D12_UNORDERED_ACCESS_VIEW_DESC const& desc);

    // Raster (graphics) bind state, separate from the compute/RT state above: graphics binds through a distinct root-signature bind point.
    // That is SetGraphicsRootSignature / SetGraphicsRootDescriptorTable.
    // The bound layout supplies each slot's root-parameter indices; one bound group per slot, declared at draw.
    // Reset on raster_bind_pipeline, and cleared at raster_end_rendering — the bind state is scoped to the pass.
    dx12_pipeline_layout const* _bound_raster_layout = nullptr;
    cc::vector<dx12_binding_group const*> _bound_raster_groups;
    sg::impl::pipeline_footprint const* _bound_raster_footprint = nullptr;
    void const* _bound_raster_footprint_owner = nullptr;
    /// The bound raster pipeline's state object, which a polyfilled mesh draw sets again after its compute half, since
    /// D3D12 has one pipeline-state slot for both.
    ID3D12PipelineState* _bound_raster_pso = nullptr;
    /// The bound strip pipeline's two state objects, by the index format whose all-ones value restarts the strip.
    /// An indexed draw sets the one its bound index buffer needs; both are null for a pipeline that is no strip.
    ID3D12PipelineState* _bound_raster_pso_32 = nullptr;
    ID3D12PipelineState* _bound_raster_pso_16 = nullptr;
    void select_strip_cut();
    /// The raster inline constants as last set, which a polyfilled mesh draw's compute half is handed too.
    cc::vector<u32> _raster_inline_constants;

    // The live array declarations of the raster bind point, met at every draw by _bound_raster_groups; ended with the scope.
    sg::impl::array_declaration_book _raster_arrays;

    // Vertex / index buffers currently bound to the IA, slot-indexed; a null entry is an unbound slot.
    // Kept so their vertex_read / index_read accesses can be declared for hazard barriers at draw time, the point the GPU reads them.
    // Same rhythm compute uses for its bound groups, and cleared at raster_end_rendering with the rest of the bind state.
    cc::fixed_vector<dx12_buffer_handle, sg::max_vertex_buffers> _bound_vertex_buffers;
    dx12_buffer_handle _bound_index_buffer;

    // What the bound index buffer contributes to the alignment rule an indexed draw must satisfy.
    // See sg::index_buffer_offset_alignment; every backend carries this check.
    sg::index_format _index_format = sg::index_format::uint16;
    isize _index_view_offset_in_bytes = 0;

    // The async-upload completions this list must observe: one entry per distinct timeline, at the highest value
    // that timeline owes it.
    // A LIST rather than a single value because completion timelines are per resource — collapsing them to one max
    // would be comparing values from unrelated fences, which is exactly the bug out-of-order selection introduced.
    // At submit the direct queue issues one Wait per entry, so the list sees every async write it touches.
    // Filled by fold_transfer_waits at submit, from the touched set.
    // The reverse stamp — defer a later async upload behind this list — is applied to the touched sets at submit.
    cc::vector<dx12_group_value> _required_copy_waits;

    // The async-download completions this list must observe, same shape and same reason.
    // A buffer folds in only when this list writes it, since two reads never conflict.
    // A texture folds in whatever the access, since its entry barrier can change the layout the copy queue is reading.
    cc::vector<dx12_group_value> _required_download_waits;

protected:
    // Reached through the base's cmd.upload / cmd.download / cmd.copy scopes.
    void transition_texture_layout(sg::raw_texture_handle texture,
                                   sg::texture_layout layout,
                                   cc::optional<sg::subresource_range> const& range) override;
    void freeze_texture_layout(sg::raw_texture_handle texture,
                               sg::texture_layout layout,
                               sg::pipeline_stage_flags stages,
                               sg::access_flags access) override;
    void touch_for_freeze(sg::raw_buffer_handle const& buffer) override;

    void upload_bytes_to_buffer(sg::raw_buffer_handle buffer, cc::span<byte const> data, isize offset_in_bytes) override;

    void upload_bytes_to_texture(sg::raw_texture_handle texture,
                                 cc::span<byte const> pixels,
                                 sg::subresource_index const& subresource,
                                 sg::texture_region const& region) override;

    [[nodiscard]] sg::bytes_future download_bytes_from_buffer(sg::raw_buffer_handle buffer,
                                                              isize offset_in_bytes,
                                                              isize size_in_bytes) override;

    [[nodiscard]] sg::bytes_future download_bytes_from_texture(sg::raw_texture_handle texture,
                                                               sg::subresource_index const& subresource,
                                                               sg::texture_region const& region) override;

    void copy_buffer_region(sg::raw_buffer_handle src,
                            sg::raw_buffer_handle dst,
                            isize src_offset_in_bytes,
                            isize dst_offset_in_bytes,
                            isize size_in_bytes) override;

    void copy_buffer_to_texture(sg::raw_buffer_handle src,
                                isize src_offset_in_bytes,
                                isize src_row_pitch_in_bytes,
                                sg::raw_texture_handle dst,
                                sg::subresource_index const& subresource,
                                sg::texture_region const& region) override;
    void copy_texture_to_texture(sg::raw_texture_handle src,
                                 sg::subresource_index const& src_subresource,
                                 sg::texture_region const& region,
                                 sg::raw_texture_handle dst,
                                 sg::subresource_index const& dst_subresource,
                                 tg::pos3i dst_offset) override;
    void copy_texture_to_buffer(sg::raw_texture_handle src,
                                sg::subresource_index const& subresource,
                                sg::texture_region const& region,
                                sg::raw_buffer_handle dst,
                                isize dst_offset_in_bytes,
                                isize dst_row_pitch_in_bytes) override;

    // ClearUnorderedAccessView* where the resource has a UAV, the upload sg::command_list falls back to otherwise.
    void copy_fill_buffer(sg::raw_buffer_handle const& dst, isize offset_in_bytes, isize size_in_bytes, u32 value) override;
    void copy_clear_texture(sg::raw_texture_handle const& texture,
                            sg::subresource_range const& range,
                            sg::impl::texture_clear_value const& value) override;

    // PIX events in their unformatted ANSI form, which PIX and RenderDoc read without WinPixEventRuntime.
    void debug_marker_begin(cc::string_view name, bool inside_rendering) override;
    void debug_marker_end(bool inside_rendering) override;
    void debug_marker_insert(cc::string_view name, bool inside_rendering) override;

    // Compute recording (reached through cmd.compute). Bodies in dx12_command_list.cc.
    void compute_bind_pipeline(sg::compute_pipeline const& pipeline) override;
    void compute_bind_group(int group_index, sg::binding_group const& group) override;
    void compute_dispatch(int x, int y, int z) override;
    void compute_dispatch_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes) override;
    [[nodiscard]] u32 compute_declare_array_buffer_access(cc::string_view binding_name,
                                                          cc::span<sg::array_buffer_access const> elements) override;
    [[nodiscard]] u32 compute_declare_array_texture_access(cc::string_view binding_name,
                                                           cc::span<sg::array_texture_access const> elements) override;
    void withdraw_array_declaration(u32 id) override;
    void compute_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) override;

    // Raster rendering scope (reached through cmd.raster). Bodies in dx12_command_list.raster.cc.
    void raster_begin_rendering(sg::rendering_info const& info) override;
    void raster_end_rendering() override;

    // Raster draw recording, reached through cmd.raster / cmd.raster.manual; bodies in dx12_command_list.raster.cc.
    // bind_pipeline binds the graphics root signature + PSO + IA topology.
    // The rest configure IA / dynamic state and record draws through the graphics bind point.
    // Valid only inside an open rendering scope.
    void raster_bind_pipeline(sg::raster_pipeline const& pipeline) override;
    void raster_bind_group(int group_index, sg::binding_group const& group) override;
    void raster_bind_vertex_buffers(int first_slot, cc::span<sg::vertex_buffer_view const> views) override;
    void raster_bind_index_buffer(sg::index_buffer_view const& view) override;
    [[nodiscard]] u32 raster_declare_array_buffer_access(cc::string_view binding_name,
                                                         cc::span<sg::array_buffer_access const> elements) override;
    [[nodiscard]] u32 raster_declare_array_texture_access(cc::string_view binding_name,
                                                          cc::span<sg::array_texture_access const> elements) override;
    void raster_set_viewport(sg::viewport const& vp) override;
    void raster_set_scissor(tg::aabb2i const& rect) override;
    void raster_set_viewports(cc::span<sg::viewport const> viewports) override;
    void raster_set_scissors(cc::span<tg::aabb2i const> rects) override;
    void raster_set_stencil_reference(u32 reference) override;
    void raster_set_blend_constants(tg::vec4f constants) override;
    void raster_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) override;
    void raster_draw(sg::draw_config const& config) override;
    void raster_draw_mesh_tasks(int x, int y, int z) override;
    void raster_draw_indexed(sg::draw_indexed_config const& config) override;
    void raster_draw_indexed_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes, isize count) override;
    void raster_prepare_group(sg::raster_pipeline const& pipeline, int group_index, sg::binding_group const& group) override;
    void raster_prepare_buffer(sg::raw_buffer_handle const& buffer,
                               sg::pipeline_stage_flags stages,
                               sg::access_flags access) override;
    void raster_draw_indexed_indirect_count(sg::raw_buffer_handle const& args,
                                            isize offset_in_bytes,
                                            sg::raw_buffer_handle const& count,
                                            isize count_offset_in_bytes,
                                            isize max_count) override;
    void raster_draw_mesh_tasks_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes, isize count) override;
    void raster_draw_mesh_polyfilled(sg::impl::mesh_polyfill_state const& polyfill, int x, int y, int z) override;
    void raster_draw_mesh_polyfilled_indirect(sg::impl::mesh_polyfill_state const& polyfill,
                                              sg::raw_buffer_handle const& args,
                                              isize offset_in_bytes,
                                              isize count) override;

    // Ray-tracing acceleration-structure builds (reached through cmd.raytracing). Bodies in dx12_raytracing.cc.
    [[nodiscard]] bool raytracing_is_supported() const override;
    [[nodiscard]] sg::blas_handle raytracing_build_blas_triangles(cc::span<sg::blas_triangles const> geometries,
                                                                  sg::accel_build_flags flags,
                                                                  int hit_record_stride,
                                                                  sg::allocation_info const& storage) override;
    [[nodiscard]] sg::micromap_handle raytracing_build_micromap(sg::micromap_triangles const& triangles,
                                                                sg::allocation_info const& storage) override;
    [[nodiscard]] sg::blas_handle raytracing_build_blas_aabbs(cc::span<sg::blas_aabbs const> geometries,
                                                              sg::accel_build_flags flags,
                                                              int hit_record_stride,
                                                              sg::allocation_info const& storage) override;
    void raytracing_refit_blas_triangles(sg::blas const& target, cc::span<sg::blas_triangles const> geometries) override;
    void raytracing_refit_blas_aabbs(sg::blas const& target, cc::span<sg::blas_aabbs const> geometries) override;
    [[nodiscard]] sg::raw_buffer_handle raytracing_write_compacted_sizes(cc::span<sg::blas_handle const> built) override;
    [[nodiscard]] sg::blas_handle raytracing_compact_blas(sg::blas const& source,
                                                          isize size_in_bytes,
                                                          sg::allocation_info const& storage) override;
    [[nodiscard]] sg::tlas_handle raytracing_build_tlas(cc::span<sg::tlas_instance const> instances,
                                                        sg::accel_build_flags flags,
                                                        sg::lifetime_scope scope) override;
    [[nodiscard]] sg::tlas_handle raytracing_build_transient_tlas(cc::span<sg::tlas_instance_ref const> instances,
                                                                  sg::accel_build_flags flags) override;
    [[nodiscard]] sg::tlas_handle raytracing_build_written_tlas(cc::span<sg::tlas_instance const> instances,
                                                                sg::gpu_tlas_instances const& written,
                                                                sg::accel_build_flags flags,
                                                                sg::lifetime_scope scope) override;
    [[nodiscard]] sg::tlas_handle raytracing_build_written_transient_tlas(cc::span<sg::tlas_instance_ref const> instances,
                                                                          sg::gpu_tlas_instances const& written,
                                                                          sg::accel_build_flags flags) override;
    // Every build above: `Instance` holds its BLAS or borrows it, and a borrowed one is not kept.
    // `written` is null, or the records a shader wrote, copied after the host's instances.
    template <class Instance>
    [[nodiscard]] sg::tlas_handle build_tlas_of(cc::span<Instance const> instances,
                                                sg::gpu_tlas_instances const* written,
                                                sg::accel_build_flags flags,
                                                sg::lifetime_scope scope);
    void raytracing_update_partitioned_tlas(sg::partitioned_tlas const& ptlas,
                                            sg::ptlas_operations const& ops,
                                            bool is_first,
                                            cc::vector<sg::blas_handle>&& released) override;
    [[nodiscard]] sg::cluster_set_handle raytracing_build_clusters(cc::span<sg::cluster_triangles const> clusters,
                                                                   sg::accel_build_flags flags) override;
    void raytracing_build_clusters_indirect(sg::cluster_pool const& pool,
                                            sg::cluster_indirect_build const& build) override;
    [[nodiscard]] cc::vector<sg::blas_handle> raytracing_build_cluster_blas(sg::cluster_set_handle const& clusters,
                                                                            cc::span<sg::cluster_range const> ranges,
                                                                            sg::accel_build_flags flags,
                                                                            int hit_record_stride) override;
    void raytracing_update_partitioned_tlas_indirect(sg::partitioned_tlas const& ptlas,
                                                     sg::ptlas_indirect_operations const& ops,
                                                     bool is_first,
                                                     cc::vector<sg::blas_table_handle>&& released) override;

    // Ray-tracing dispatch, reached through cmd.raytracing.
    // Bodies in dx12_command_list.cc, next to the compute equivalents — ray tracing binds through the compute root signature.
    void raytracing_bind_pipeline(sg::raytracing_pipeline const& pipeline) override;
    void raytracing_bind_group(int group_index, sg::binding_group const& group) override;
    void raytracing_dispatch_rays(sg::raytracing_shader_table const& table,
                                  sg::raygen_index raygen,
                                  int width,
                                  int height,
                                  int depth) override;

    // GPU queries (reached through cmd.query). Bodies in dx12_command_list.queries.cc.
    [[nodiscard]] bool query_timestamps_supported() const override;
    [[nodiscard]] sg::gpu_timestamp query_record_gpu_timestamp() override;

private:
    // The native scope declares an access for code sg cannot see into, which is exactly what track_* is for.
    friend class dx12_native_scope;

    // Declare `stages`/`access` on `buffer` for this list's slot, emit the intra-list barrier the tracker asks for, and record the buffer so its slot is finalized at submit/drop.
    // The barrier is precise (COPY_DEST→COPY_SOURCE and the like), with no bounce through COMMON.
    // Cross-list ordering rides on D3D12's decay of buffers to COMMON at ExecuteCommandLists, so no trailing barrier is needed.
    // An access landing in the write bucket of an array member counts toward _member_writes.
    // `from_array_application` makes the buffer one, and the result says whether the op already held a write of it.
    // Also files the buffer into the touched set, and into the written one for a write, which fold_transfer_waits reads at submit.
    /// Binds the context's debug window for the epoch being recorded at `layout`'s root UAV.
    /// A pipeline whose code writes records declares its appends, which no other append orders against.
    void bind_debug_window(dx12_pipeline_layout const& layout,
                           sg::impl::pipeline_footprint const& footprint,
                           bool is_graphics);

    /// Points each of `layout`'s sampler tables at its interned state; called wherever its root signature is set.
    void bind_sampler_tables(dx12_pipeline_layout const& layout, bool is_graphics);

    sg::impl::member_track track_buffer_access(dx12_buffer_handle const& buffer,
                                               sg::pipeline_stage_flags stages,
                                               sg::access_flags access,
                                               bool from_array_application = false);

    /// One polyfilled mesh draw, of the grid `x, y, z`, or of the record of `dispatch_args` at `offset_in_bytes` of
    /// `args` where it is non-null.
    void draw_mesh_polyfilled(sg::impl::mesh_polyfill_state const& polyfill,
                              cc::fixed_array<int, 3> grid,
                              dx12_buffer_handle const& args,
                              isize offset_in_bytes);

    // Shared BLAS build for both geometry families.
    // Prebuild-query the translated geometry descs, allocate the persistent result + transient scratch, barrier + record the build, and wrap it in a dx12_blas.
    // `input_buffers` are the geometry's build-input buffers, tracked accel_read to order any prior upload.
    [[nodiscard]] sg::blas_handle build_blas_common(cc::span<D3D12_RAYTRACING_GEOMETRY_DESC const> geometry_descs,
                                                    cc::span<dx12_buffer_handle const> input_buffers,
                                                    sg::accel_build_flags flags,
                                                    int geometry_count,
                                                    sg::allocation_info const& storage);

    // Shared in-place refit for both geometry families: PERFORM_UPDATE with the target as source and destination,
    // transient update scratch, and no prebuild query.
    void refit_blas_common(sg::blas const& target,
                           cc::span<D3D12_RAYTRACING_GEOMETRY_DESC const> geometry_descs,
                           cc::span<dx12_buffer_handle const> input_buffers);

    // Declare `stages`/`access`/`layout` over `range` on `texture` for this list's slot.
    // Emit the per-box layout-transition barriers the tracker asks for, and record the texture so its slot is finalized at submit/drop.
    // Called before every op that reads or writes a texture: transfers, copies, compute and ray-tracing dispatches, draws, and the rendering scope's target transitions.
    // Counts toward _member_writes as the buffer form does.
    sg::impl::member_track track_texture_access(dx12_texture_handle const& texture,
                                                sg::subresource_range range,
                                                sg::pipeline_stage_flags stages,
                                                sg::access_flags access,
                                                sg::texture_layout layout,
                                                bool from_array_application = false);

    // Declare the hazard accesses a draw consumes before flushing: each bound group's buffer/texture views, the bound vertex buffers, and when `indexed` the index buffer.
    // Called by raster_draw / raster_draw_indexed just before flush_barriers and the draw.
    void declare_raster_draw_barriers(bool indexed);

    // Meet one bind point's live array declarations with its bound groups' array bindings and `footprint`, and track
    // what sg::impl::array_declaration_book::apply decides.
    // An element out of range or vacant asserts the first time it meets a group.
    // `pipeline` is the bound pipeline, which names what a mismatch is logged against, and `op_stages` the op's stages.
    void declare_array_accesses(cc::span<dx12_binding_group const* const> groups,
                                sg::impl::pipeline_footprint const* footprint,
                                void const* pipeline,
                                sg::pipeline_stage_flags op_stages,
                                sg::impl::array_declaration_book& book);

    /// Declares every bound group's views at an op of `op_stages`, as `footprint` says the code touches them.
    /// Sets the software walk's pool and roots, for a layout that carries them, right before an op runs.
    void bind_software_trace(dx12_pipeline_layout const& layout,
                             cc::span<dx12_binding_group const* const> groups,
                             bool is_graphics);
    void declare_group_accesses(cc::span<dx12_binding_group const* const> groups,
                                sg::impl::pipeline_footprint const* footprint,
                                sg::pipeline_stage_flags op_stages);
    /// One group's views, bound at `group_index`, as `footprint` says an op of `op_stages` touches them.
    void declare_group_views(int group_index,
                             dx12_binding_group const& group,
                             sg::impl::pipeline_footprint const* footprint,
                             sg::pipeline_stage_flags op_stages);

    /// The debug window bound with the current pipeline, which every op declares as an append.
    void declare_debug_window(sg::impl::pipeline_footprint const* footprint, sg::pipeline_stage_flags op_stages);
    dx12_buffer_handle _bound_debug_window;
};

#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/optional.hh>
#include <shaped-graphics/barrier/resource_access.hh>
#include <shaped-graphics/bytes_future.hh>
#include <shaped-graphics/command_list/array_access_declaration.hh>
#include <shaped-graphics/command_list/compute.hh>
#include <shaped-graphics/command_list/copy.hh>
#include <shaped-graphics/command_list/download.hh>
#include <shaped-graphics/command_list/impl/aliasing_scope.hh>
#include <shaped-graphics/command_list/query.hh>
#include <shaped-graphics/command_list/raster.hh>
#include <shaped-graphics/command_list/raytracing.hh>
#include <shaped-graphics/command_list/upload.hh>
#include <shaped-graphics/context/metrics.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-graphics/query/gpu_timestamp.hh>
#include <shaped-graphics/raster/raster_pipeline.hh> // impl::mesh_polyfill_state
#include <shaped-graphics/raster/raster_target_formats.hh>
#include <shaped-graphics/resource/subresource.hh> // subresource_range (the open rendering's targets)

/// Records GPU work, and is submitted through the context that created it.
/// Single-use and single-threaded: recorded by one thread, then submitted or dropped exactly once, in the epoch it was opened in.
/// Letting a list go out of scope un-consumed auto-drops it and warns — a safety net, not the intended path.
/// See libs/graphics/shaped-graphics/docs/concepts/command-recording.md.
class sg::command_list
{
public:
    virtual ~command_list();

    /// The epoch this list was opened in.
    /// It must be submitted or dropped before that epoch advances.
    [[nodiscard]] epoch created_in_epoch() const { return _epoch; }

    /// The context that created this list, which always outlives it.
    /// Lets a consumer holding only the command list reach the context — to acquire a pipeline, say — without threading it separately.
    /// (`class context` disambiguates the type from this accessor of the same name.)
    [[nodiscard]] class context& context() const { return *_context; }

    // Transfer facades — the host↔device and device→device copies recorded at this point in the list.

    /// Host→device upload facade: `cmd.upload.bytes_to_buffer(...)` / `cmd.upload.data_to_buffer(...)`.
    command_list_upload_scope upload;

    /// Device→host download facade: `cmd.download.bytes_from_buffer(...)` / `cmd.download.data_from_buffer<T>(...)`.
    command_list_download_scope download;

    /// Device→device copy facade: `cmd.copy.buffer_bytes_region(...)` / `cmd.copy.buffer_data_region<T>(...)`.
    command_list_copy_scope copy;

    /// Compute facade: `cmd.compute.bind_pipeline(...)` / `.bind_group(...)` / `.dispatch_groups(...)` / `.dispatch_threads(...)`.
    command_list_compute_scope compute;

    /// Raster facade: `cmd.raster.render_to(...)` opens a rendering scope over a set of targets;
    /// `cmd.raster.manual.begin_rendering(...)` / `.end_rendering()` do it by hand.
    command_list_raster_scope raster;

    /// Ray-tracing facade: `cmd.raytracing.build_blas(...)` / `.build_tlas(...)` / `.bind_pipeline(...)` / `.dispatch_rays(...)` / `.is_supported()`.
    command_list_raytracing_scope raytracing;

    /// GPU-query facade: `cmd.query.record_gpu_timestamp()` / `.is_supported()`.
    command_list_query_scope query;

    /// Leave `range` of `texture` in `layout` when this list submits, transitioning it here rather than at its next use.
    /// The point is what the *next* consumer finds: a list that ends somewhere specific saves the one after it a
    /// transition, and an async transfer needs the texture settled by the direct queue before it runs at all.
    /// Buffers have no layout and take no overload.
    /// `layout` must not be `undefined`.
    void ensure_layout(raw_texture_handle texture, texture_layout layout, cc::optional<subresource_range> range = {});

    /// Leave `range` of `texture` in the layout an async or streaming transfer of `direction` needs.
    /// A convenience over ensure_layout with the layout the **backend** picks, which is the reason to prefer it: a
    /// caller who names a layout by hand has to revisit it whenever a backend's answer changes, and today's answer
    /// is `general` everywhere only because honouring the direction is postponed.
    /// A transfer that finds the texture elsewhere still works — it submits a fixup of its own and warns — so this is
    /// how a caller avoids the warning rather than a precondition.
    void prepare_for_async(raw_texture_handle texture,
                           async_direction direction,
                           cc::optional<subresource_range> range = {});

    /// Freezes `buffer`: nothing writes it again, on any list, for the rest of its life.
    /// Every write must be recorded before this, in this list or in one submitted before it.
    /// **Once this list is submitted, a list recorded after that reads the buffer untracked**: no barrier, no transfer
    /// wait and no entry in its touched sets, which is what makes a resource read by thousands of ops a frame cheap.
    /// A list recorded while this one is still open tracks it as before, and may only read it.
    /// A write after the freeze is an error, on any list and through any transfer, as is freezing it twice.
    /// Dropping this list undoes the freeze.
    void freeze(raw_buffer_handle buffer);

    /// Freezes the whole of `texture` in `layout`, transitioning it there, on the same terms as a buffer.
    /// Every later access reads it in `layout`, or in any layout where `layout` is `general`, which serves every read:
    /// a texture frozen in `shader_texture` is sampled, never copied from.
    /// `layout` must be one a texture is read in: `general`, `shader_texture`, `shader_image`, `depth_readonly` or `copy_src`.
    void freeze(raw_texture_handle texture, texture_layout layout = texture_layout::shader_texture);

    // GPU debug markers — named regions a capture tool (PIX, RenderDoc, Nsight, Xcode, a browser's) shows over the
    // commands between them.
    // They change nothing the GPU does, and a backend or a build without a marker API records none.

    /// Opens a marker region named `name` that ends when the returned scope does: `auto m = cmd.debug_marker("shadows");`.
    /// Regions nest, and one opened inside a rendering scope must end inside it, as one opened outside must end outside.
    /// Every region must end before this list is submitted or dropped.
    /// On webgpu and metal a region opened inside a rendering scope records nothing, since a pass is theirs to split.
    [[nodiscard]] debug_marker_scope debug_marker(cc::string_view name);

    /// Records a single named point, a region of no extent, under the same rules as debug_marker.
    void insert_debug_marker(cc::string_view name);

protected:
    command_list(sg::context& ctx, epoch created_in);

    /// The threads of the `dispatch_threads` being recorded, which a backend writes where the bound layout holds the
    /// grid and metal dispatches exactly; zero for a dispatch by groups.
    int _dispatch_grid[3] = {};

    // Backend seams the seven scopes forward to; each op's contract is documented on its scope.
    // They are friends so the scopes can reach these.
    friend class command_list_upload_scope;
    friend class command_list_download_scope;
    friend class command_list_copy_scope;
    friend class command_list_compute_scope;
    friend class command_list_raytracing_scope;
    friend class command_list_query_scope;
    friend class command_list_raster_scope;
    friend class command_list_raster_manual_scope;
    friend class rendering_scope;
    friend class debug_marker_scope;

    /// Transition `range` of `texture` to `layout`, declared and flushed like any other access.
    /// `range` unset means the whole texture.
    virtual void transition_texture_layout(raw_texture_handle texture,
                                           texture_layout layout,
                                           cc::optional<subresource_range> const& range) = 0;

    /// Transition all of `texture` to `layout` for a freeze, declared as read by `stages` with `access`.
    /// Unlike a pure transition this has a destination scope, so the reads after it in this list are ordered after it.
    /// The default is `transition_texture_layout`, which serves a backend that orders textures by itself.
    virtual void freeze_texture_layout(raw_texture_handle texture,
                                       texture_layout layout,
                                       pipeline_stage_flags stages,
                                       access_flags access);

    /// Files `buffer` into this list's touched set without declaring an access, so the list waits on any transfer still
    /// filling it: the lists after the freeze read it untracked, and wait on nothing.
    /// The default does nothing, which serves a backend that never skips tracking a frozen buffer.
    virtual void touch_for_freeze(raw_buffer_handle const& buffer);

    virtual void upload_bytes_to_buffer(raw_buffer_handle buffer, cc::span<byte const> data, isize offset_in_bytes) = 0;

    virtual void upload_bytes_to_texture(raw_texture_handle texture,
                                         cc::span<byte const> pixels,
                                         subresource_index const& subresource,
                                         texture_region const& region) = 0;

    [[nodiscard]] virtual bytes_future download_bytes_from_buffer(raw_buffer_handle buffer,
                                                                  isize offset_in_bytes,
                                                                  isize size_in_bytes) = 0;

    [[nodiscard]] virtual bytes_future download_bytes_from_texture(raw_texture_handle texture,
                                                                   subresource_index const& subresource,
                                                                   texture_region const& region) = 0;

    virtual void copy_buffer_region(raw_buffer_handle src,
                                    raw_buffer_handle dst,
                                    isize src_offset_in_bytes,
                                    isize dst_offset_in_bytes,
                                    isize size_in_bytes) = 0;

    // The facade has resolved the region and checked the subresource, the alignments and the buffer's extent.
    virtual void copy_buffer_to_texture(raw_buffer_handle src,
                                        isize src_offset_in_bytes,
                                        isize src_row_pitch_in_bytes,
                                        raw_texture_handle dst,
                                        subresource_index const& subresource,
                                        texture_region const& region) = 0;

    // The facade has resolved the region and checked the subresource, the alignments and the buffer's extent.
    virtual void copy_texture_to_buffer(raw_texture_handle src,
                                        subresource_index const& subresource,
                                        texture_region const& region,
                                        raw_buffer_handle dst,
                                        isize dst_offset_in_bytes,
                                        isize dst_row_pitch_in_bytes) = 0;

    // The facade has resolved the box and checked the formats, the subresources and the bounds on both sides.
    virtual void copy_texture_to_texture(raw_texture_handle src,
                                         subresource_index const& src_subresource,
                                         texture_region const& region,
                                         raw_texture_handle dst,
                                         subresource_index const& dst_subresource,
                                         tg::pos3i dst_offset) = 0;

    // The facade has checked the usage, the alignment and the bounds, and the range is not empty.
    // This default uploads the words, which every backend can do; a backend with a native fill overrides it.
    virtual void copy_fill_buffer(raw_buffer_handle const& dst, isize offset_in_bytes, isize size_in_bytes, u32 value);

    // The facade has checked the usage, the format against the value's kind and the range, which is not empty.
    // This default uploads the texels of each subresource; a backend with a native clear overrides it.
    virtual void copy_clear_texture(raw_texture_handle const& texture,
                                    subresource_range const& range,
                                    impl::texture_clear_value const& value);

    // GPU debug markers (reached through debug_marker and insert_debug_marker); the facade keeps them balanced.
    // `inside_rendering` says whether a rendering scope is open.
    // The defaults record nothing.
    virtual void debug_marker_begin(cc::string_view name, bool inside_rendering);
    virtual void debug_marker_end(bool inside_rendering);
    virtual void debug_marker_insert(cc::string_view name, bool inside_rendering);

    virtual void compute_bind_pipeline(compute_pipeline const& pipeline) = 0;
    virtual void compute_bind_group(int group_index, binding_group const& group) = 0;
    virtual void compute_dispatch(int x, int y, int z) = 0;
    // The facade has checked the usage, the alignment and the bounds; the backend declares `args` as an indirect read.
    virtual void compute_dispatch_indirect(raw_buffer_handle const& args, isize offset_in_bytes) = 0;
    virtual void compute_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) = 0;

    // Records explicit per-element access for an array/bindless binding (reached through cmd.compute and cmd.raytracing).
    // Split by resource family: buffers carry no layout, textures do.
    // Each returns the id of a declaration in force until withdraw_array_declaration ends it.
    [[nodiscard]] virtual u32 compute_declare_array_buffer_access(cc::string_view binding_name,
                                                                  cc::span<array_buffer_access const> elements) = 0;
    [[nodiscard]] virtual u32 compute_declare_array_texture_access(cc::string_view binding_name,
                                                                   cc::span<array_texture_access const> elements) = 0;

    // Ends declaration `id`, which is live: the token guarantees it.
    virtual void withdraw_array_declaration(u32 id) = 0;

    // The id a backend's next array declaration takes, unique within this list.
    [[nodiscard]] u32 next_array_declaration_id() { return ++_last_array_declaration_id; }

    // Raster rendering scope (reached through cmd.raster).
    // begin_rendering transitions each target to its render-target / depth-stencil layout, binds the
    // color/depth targets to the output-merger, and applies each target's clear / discard.
    // end_rendering closes the scope.
    // Calls must be balanced.
    virtual void raster_begin_rendering(rendering_info const& info) = 0;
    virtual void raster_end_rendering() = 0;

    // What every raster facade calls instead of the three seams they wrap.
    // They track which target set is open, and refuse a pipeline that names another.
    void open_rendering(rendering_info const& info);
    void close_rendering();
    void bind_raster_pipeline(raster_pipeline const& pipeline);

    // What every facade calls instead of the bind, dispatch and draw seams.
    // They keep what is bound, for the portability checks a context may have on (impl::aliasing_scope), and forward.
    void bind_compute_pipeline(compute_pipeline const& pipeline);
    void bind_compute_group(int group_index, binding_group const& group);
    void dispatch(int x, int y, int z);
    void dispatch_indirect(raw_buffer_handle const& args, isize offset_in_bytes);
    void bind_raster_group(int group_index, binding_group const& group);
    void bind_raster_vertex_buffers(int first_slot, cc::span<vertex_buffer_view const> views);
    void bind_raster_index_buffer(index_buffer_view const& view);
    void draw(draw_config const& config);
    void draw_indexed(draw_indexed_config const& config);
    void draw_mesh_tasks(int x, int y, int z);
    void draw_indexed_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count);
    void draw_indexed_indirect_count(raw_buffer_handle const& args,
                                     isize offset_in_bytes,
                                     raw_buffer_handle const& count,
                                     isize count_offset_in_bytes,
                                     isize max_count);
    void draw_mesh_tasks_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count);
    void prepare_raster_group(raster_pipeline const& pipeline, int group_index, binding_group const& group);
    void prepare_raster_buffer(raw_buffer_handle const& buffer, pipeline_stage_flags stages, access_flags access);
    void bind_raytracing_pipeline(raytracing_pipeline const& pipeline);
    void bind_raytracing_group(int group_index, binding_group const& group);
    void dispatch_rays(raytracing_shader_table const& table, raygen_index raygen, int width, int height, int depth);

    // Raster draw recording (reached through cmd.raster / cmd.raster.manual).
    // bind_pipeline sets the graphics PSO + root signature and the IA topology, bind_group binds through
    // that root signature, and the set/bind ops configure IA + dynamic state.
    // All are valid only inside an open rendering scope, which the backend asserts.
    virtual void raster_bind_pipeline(raster_pipeline const& pipeline) = 0;
    virtual void raster_bind_group(int group_index, binding_group const& group) = 0;
    virtual void raster_bind_vertex_buffers(int first_slot, cc::span<vertex_buffer_view const> views) = 0;
    virtual void raster_bind_index_buffer(index_buffer_view const& view) = 0;

    // The raster twin of the compute pair above, in force for every draw rather than every dispatch.
    // The graphics bind point keeps its own declarations, since its bound groups are its own, and they end with the rendering scope.
    [[nodiscard]] virtual u32 raster_declare_array_buffer_access(cc::string_view binding_name,
                                                                 cc::span<array_buffer_access const> elements) = 0;
    [[nodiscard]] virtual u32 raster_declare_array_texture_access(cc::string_view binding_name,
                                                                  cc::span<array_texture_access const> elements) = 0;
    virtual void raster_set_viewport(viewport const& vp) = 0;
    virtual void raster_set_scissor(tg::aabb2i const& rect) = 0;
    /// A backend without sg::feature::multi_viewport keeps this one, which takes a single viewport.
    virtual void raster_set_viewports(cc::span<viewport const> viewports);
    virtual void raster_set_scissors(cc::span<tg::aabb2i const> rects);
    virtual void raster_set_stencil_reference(u32 reference) = 0;
    virtual void raster_set_blend_constants(tg::vec4f constants) = 0;
    virtual void raster_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) = 0;
    virtual void raster_draw(draw_config const& config) = 0;
    virtual void raster_draw_indexed(draw_indexed_config const& config) = 0;
    // A mesh-shaded pipeline is bound, and every count is positive.
    virtual void raster_draw_mesh_tasks(int x, int y, int z) = 0;
    // `count` draws of `sg::draw_indexed_args` records from `offset_in_bytes` on; count > 0.
    // The facade has checked the usage, the alignment and the bounds; the backend declares `args` as an indirect read.
    virtual void raster_draw_indexed_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count) = 0;
    // The same with the count read from `count` at `count_offset_in_bytes` when it runs, at most `max_count` > 0.
    // Reached only on a context that supports sg::feature::indirect_draw_count; the backend declares both buffers as indirect reads.
    virtual void raster_draw_indexed_indirect_count(raw_buffer_handle const& args,
                                                    isize offset_in_bytes,
                                                    raw_buffer_handle const& count,
                                                    isize count_offset_in_bytes,
                                                    isize max_count);
    // Outside a rendering scope: track what a draw of `pipeline` would make of `group` bound at `group_index`, or the
    // access named, without flushing, so the barrier goes out with the next batch, which is at the latest the scope's opening.
    // The default tracks nothing, which is right for a backend that never closes a scope around a barrier: the draw still
    // declares all of it, and preparing only moves where a barrier lands.
    virtual void raster_prepare_group(raster_pipeline const& pipeline, int group_index, binding_group const& group);
    virtual void raster_prepare_buffer(raw_buffer_handle const& buffer, pipeline_stage_flags stages, access_flags access);
    // The same for a mesh draw, whose records are `dispatch_args`; a mesh-shaded pipeline is bound.
    virtual void raster_draw_mesh_tasks_indirect(raw_buffer_handle const& args, isize offset_in_bytes, isize count) = 0;
    // A mesh draw of a pipeline that polyfills its mesh stage, bound, with every count positive: dispatch `polyfill`'s
    // compute half over the bound groups, then draw what it wrote (libs/graphics/shaped-graphics/docs/concepts/mesh-polyfill.md).
    // Reached only on a context whose `draws_mesh_polyfill` says so.
    virtual void raster_draw_mesh_polyfilled(impl::mesh_polyfill_state const& polyfill, int x, int y, int z);
    // The same for `count` indirect draws, whose grids are the records of `dispatch_args` from `offset_in_bytes`;
    // `polyfill.scan` is non-null.
    virtual void raster_draw_mesh_polyfilled_indirect(impl::mesh_polyfill_state const& polyfill,
                                                      raw_buffer_handle const& args,
                                                      isize offset_in_bytes,
                                                      isize count);
    // Reached only on a context whose `draws_geometry_polyfill` says so, for a draw of at least one primitive.
    virtual void raster_draw_geometry_polyfilled(impl::mesh_polyfill_state const& polyfill,
                                                 impl::geometry_polyfill_draw const& draw);
    // Reached only on a context whose `draws_geometry_mesh_route` says so, for a draw of at least one primitive.
    virtual void raster_draw_geometry_meshed(impl::geometry_polyfill_draw const& draw);
    // Reached only on a context whose `draws_tessellation_polyfill` says so, for a draw of at least one patch; `draw`'s
    // primitives are its patches.
    virtual void raster_draw_tessellation_polyfilled(impl::tessellation_polyfill_state const& polyfill,
                                                     impl::geometry_polyfill_draw const& draw);

    // Ray-tracing acceleration-structure builds (reached through cmd.raytracing).
    // Split by geometry family, since a BLAS is triangles or AABBs and span-element overloads cannot
    // dispatch through one vtable slot.
    // Each sizes and allocates the persistent result buffer, records the build with transient scratch, and returns the handle.
    // raytracing_is_supported gates them; a backend without RT returns false.
    [[nodiscard]] virtual bool raytracing_is_supported() const = 0;
    // `hit_record_stride` is what each geometry's record offset advances by, which only metal bakes in.
    // `storage` places the result, dedicated where it names no heap; a placement must hold the size the build queries.
    [[nodiscard]] virtual blas_handle raytracing_build_blas_triangles(cc::span<blas_triangles const> geometries,
                                                                      accel_build_flags flags,
                                                                      int hit_record_stride,
                                                                      allocation_info const& storage) = 0;
    // Reached only where the context reports sg::feature::opacity_micromap; the scope checks that first.
    [[nodiscard]] virtual micromap_handle raytracing_build_micromap(micromap_triangles const& triangles,
                                                                    allocation_info const& storage) = 0;
    [[nodiscard]] virtual blas_handle raytracing_build_blas_aabbs(cc::span<blas_aabbs const> geometries,
                                                                  accel_build_flags flags,
                                                                  int hit_record_stride,
                                                                  allocation_info const& storage) = 0;
    // Refits `target` in place from `geometries`, after the scope checked them against the layout its build recorded.
    // No allocation but transient update scratch, and no size query: the sizes are the target's.
    virtual void raytracing_refit_blas_triangles(blas const& target, cc::span<blas_triangles const> geometries) = 0;
    virtual void raytracing_refit_blas_aabbs(blas const& target, cc::span<blas_aabbs const> geometries) = 0;
    // Writes the compacted sizes of `built`, which this list just built with `allow_compaction`, as a u64 each, in their
    // order, into a transient buffer of buffer_usage::copy_src, which the scope then downloads.
    // All of them behind one wait for the builds, so it must not flush barriers per structure.
    // Null where the backend compacts nothing, which is this default.
    [[nodiscard]] virtual raw_buffer_handle raytracing_write_compacted_sizes(cc::span<blas_handle const> built);
    // Copies `source` compacted into storage of `size_in_bytes`, its compacted size, placed by `storage`.
    // Reached only where raytracing_write_compacted_sizes gave a buffer for `source`.
    [[nodiscard]] virtual blas_handle raytracing_compact_blas(blas const& source,
                                                              isize size_in_bytes,
                                                              allocation_info const& storage);
    // A backend that keeps no transient structures builds a persistent one for `scope` transient, and leaves it marked so.
    [[nodiscard]] virtual tlas_handle raytracing_build_tlas(cc::span<tlas_instance const> instances,
                                                            accel_build_flags flags,
                                                            lifetime_scope scope) = 0;
    // The instances borrow their BLASes, and the TLAS is transient.
    // This default builds a held TLAS from them, which is right for a backend that keeps no transient structures.
    [[nodiscard]] virtual tlas_handle raytracing_build_transient_tlas(cc::span<tlas_instance_ref const> instances,
                                                                      accel_build_flags flags);
    // Reached only where the context reports sg::feature::gpu_written_tlas, after the scope validated `written`, whose
    // count is above 0: the TLAS takes the host's instances, then the records, and holds every BLAS of their tables.
    [[nodiscard]] virtual tlas_handle raytracing_build_written_tlas(cc::span<tlas_instance const> instances,
                                                                    gpu_tlas_instances const& written,
                                                                    accel_build_flags flags,
                                                                    lifetime_scope scope);
    [[nodiscard]] virtual tlas_handle raytracing_build_written_transient_tlas(cc::span<tlas_instance_ref const> instances,
                                                                              gpu_tlas_instances const& written,
                                                                              accel_build_flags flags);
    // Reached only where the context reports sg::feature::partitioned_tlas, after the scope validated `ops`.
    // `is_first` says the structure has no contents yet; `released` are the blases no slot holds any more, which the
    // list keeps until it has run.
    virtual void raytracing_update_partitioned_tlas(partitioned_tlas const& ptlas,
                                                    ptlas_operations const& ops,
                                                    bool is_first,
                                                    cc::vector<blas_handle>&& released);
    // The GPU-written form, after the scope validated `ops`: the backend writes the operation array, copies each count
    // into it, and declares every buffer and blas the build reads; `released` are the tables the structure let go of.
    // Reached only where the context reports sg::feature::clustered_geometry, after the scope validated the inputs.
    [[nodiscard]] virtual cluster_set_handle raytracing_build_clusters(cc::span<cluster_triangles const> clusters,
                                                                       accel_build_flags flags);
    // `stride` is the backend's own record, which the scope does not know; the pool was bumped already.
    virtual void raytracing_build_clusters_indirect(cluster_pool const& pool, cluster_indirect_build const& build);
    [[nodiscard]] virtual cc::vector<blas_handle> raytracing_build_cluster_blas(cluster_set_handle const& clusters,
                                                                                cc::span<cluster_range const> ranges,
                                                                                accel_build_flags flags,
                                                                                int hit_record_stride);
    virtual void raytracing_update_partitioned_tlas_indirect(partitioned_tlas const& ptlas,
                                                             ptlas_indirect_operations const& ops,
                                                             bool is_first,
                                                             cc::vector<blas_table_handle>&& released);

    // Ray-tracing dispatch (reached through cmd.raytracing).
    // bind_pipeline sets the DXR state object + global root signature, and bind_group binds through that root signature, like compute.
    // dispatch_rays traces a width x height x depth grid, launching the raygen at `raygen` in `table`.
    virtual void raytracing_bind_pipeline(raytracing_pipeline const& pipeline) = 0;
    virtual void raytracing_bind_group(int group_index, binding_group const& group) = 0;
    virtual void raytracing_dispatch_rays(raytracing_shader_table const& table,
                                          raygen_index raygen,
                                          int width,
                                          int height,
                                          int depth) = 0;

    // GPU queries (reached through cmd.query).
    // record_gpu_timestamp records a point-in-time timestamp and returns a handle whose tick is resolved and read back when the list is submitted.
    // A backend without timestamp support answers false and returns an invalid query; record is always callable.
    [[nodiscard]] virtual bool query_timestamps_supported() const = 0;
    [[nodiscard]] virtual gpu_timestamp query_record_gpu_timestamp() = 0;

    epoch _epoch = epoch::invalid;
    class context* _context = nullptr; // the creating context; outlives this list

    // What this list recorded, folded into the context's stats when it submits.
    // A backend adds the barriers it emits; the scopes add draws, dispatches and inline transfers.
    impl::stat_counts _stats;

    /// What gets a caller out of a split, which the warning names.
    enum class split_remedy
    {
        /// The operation can leave the scope: a copy, or a barrier for an access first declared at a draw.
        record_outside_scope,
        /// Nothing outside the scope helps — the hazard is between two of its own draws, so the scope itself splits.
        split_scope_between_draws,
        /// The draw itself splits the scope, as a polyfilled mesh stage's does, so there is nothing to advise: counted,
        /// never warned about.
        none,
    };

    /// A backend closed the open rendering scope's pass and reopened it, forced by `cause`: "a copy", "a barrier", ….
    /// Called at the reopen, which is what a split costs: a scope whose last draw is behind it splits nothing.
    /// Counts `render_pass_splits`, and warns the first time the context sees `cause` (ctx.metrics.render_pass_split_warnings).
    void note_render_pass_split(cc::string_view cause, split_remedy remedy = split_remedy::record_outside_scope);

    friend impl::stat_counts const& impl::recorded_stats(command_list const& cmd);
    friend void impl::end_array_declarations_at_submit(command_list& cmd);
    friend void impl::complete_freezes_at_submit(command_list& cmd);
    friend bool impl::has_freezes(command_list const& cmd);

    /// Wraps declaration `id`, just made on the compute or the raster bind point, in the value that keeps it in force.
    [[nodiscard]] array_access_declaration adopt_array_declaration(u32 id, bool raster);

    /// The array a by-name declaration names, which must be a buffer array of some layout the context holds.
    /// Where a misspelled name is caught, at the declare, whatever the ops after it bind.
    [[nodiscard]] buffer_array_binding named_buffer_array(cc::string_view name);

    /// The texture form: `name` must be a texture array of some layout the context holds.
    [[nodiscard]] texture_array_binding named_texture_array(cc::string_view name);

private:
    friend class array_access_declaration;

    /// Ends `link`'s declaration from its value's side: withdrawn, or destroyed.
    void end_array_declaration(impl::array_declaration_link& link);

    /// Ends every live declaration from this list's side: the raster ones at a rendering scope's end, or all at a submit or a drop.
    void end_array_declarations(bool raster_only);

    // What this list froze, held until its submit completes the freezes or its drop undoes them.
    cc::vector<raw_buffer_handle> _frozen_buffers;
    cc::vector<raw_texture_handle> _frozen_textures;

    // Every declaration made on this list and still in force, each shared with its value.
    cc::vector<impl::array_declaration_token> _live_array_declarations;
    u32 _last_array_declaration_id = 0;

    void check_raster_aliasing(bool indexed);
    // Whether any bound tlas reaches a hit record past the end of `table`, which dispatch_rays must not submit.
    bool check_hit_records(raytracing_shader_table const& table);
    // Asserts no tlas `groups` bind is traced over a BLAS refit since it was built, and under context::hit_record_checks
    // that none reaches a cluster pool rebuilt since.
    void check_bound_tlases(cc::span<binding_group const* const> groups, cc::string_view what) const;

    // One entry per open debug marker region, innermost last: whether it opened inside a rendering scope.
    cc::vector<bool> _debug_markers;
    void end_debug_marker();

    cc::string _rendering_target_set;                              // of the open rendering, or empty
    bool _raster_is_mesh_shaded = false;                           // of the bound raster pipeline
    cc::optional<impl::mesh_polyfill_state> _raster_mesh_polyfill; // of the bound raster pipeline, where it polyfills
    cc::optional<impl::tessellation_polyfill_state> _raster_tessellation_polyfill; // likewise, for its tessellation
    int _raster_geometry_mesh_corners = 0;    // of the bound raster pipeline, where it is a geometry stage's mesh route
    bool _raster_geometry_mesh_strip = false; // and whether its draws are strips
    cc::optional<raster_target_formats> _rendering_formats; // of the open rendering, or empty when none is open

    // One entry per color and depth-stencil target of the open rendering, the subresources a copy inside the scope
    // must not name; the backend keeps each target alive for the recording, so the pointers stay valid.
    struct rendering_target
    {
        raw_texture const* texture = nullptr;
        subresource_range range = {};
    };
    cc::vector<rendering_target> _rendering_targets;

    // Asserts `subresource` of `texture` is none of the open scope's targets; `what` names the copy in the message.
    void check_copy_outside_rendering_targets(raw_texture const* texture,
                                              subresource_index const& subresource,
                                              cc::string_view what) const;

    // What is bound, by slot; the backend keeps each bound object alive for the recording, so the pointers stay valid.
    // A pipeline over another layout unbinds the groups, and one over the same layout keeps them, as webgpu does.
    // The layouts are compared by address only.
    pipeline_layout const* _compute_layout = nullptr;
    pipeline_layout const* _raster_layout = nullptr;
    binding_group const* _compute_groups[max_binding_groups] = {};
    binding_group const* _raster_groups[max_binding_groups] = {};
    pipeline_layout const* _raytracing_layout = nullptr;
    binding_group const* _raytracing_groups[max_binding_groups] = {};
    raw_buffer const* _vertex_buffers[max_vertex_buffers] = {};
    raw_buffer const* _index_buffer = nullptr;

    // Of the current dispatch and draw, kept to reuse their storage.
    impl::aliasing_scope _compute_aliasing;
    impl::aliasing_scope _raster_aliasing;

    // Each shader table and tlas dispatch_rays has checked against each other in this list, so a list logs a mismatch once.
    // Held rather than pointed at, so neither address can be reused by another table or tlas while the list records.
    // The verdict is kept too, so a second dispatch of a pair that reaches past the table is skipped as the first was.
    struct checked_trace
    {
        raytracing_shader_table_handle table;
        tlas_handle tlas;
        bool past_table_end = false;
    };
    cc::vector<checked_trace> _checked_traces;
};

/// A GPU debug marker region, open from cmd.debug_marker until this ends.
/// Pinned to its command list like a rendering scope, so it lives in the scope that opened it.
class sg::debug_marker_scope
{
public:
    ~debug_marker_scope() { _cmd.end_debug_marker(); }

    debug_marker_scope(debug_marker_scope const&) = delete;
    debug_marker_scope(debug_marker_scope&&) = delete;
    debug_marker_scope& operator=(debug_marker_scope const&) = delete;
    debug_marker_scope& operator=(debug_marker_scope&&) = delete;

private:
    friend class command_list;
    explicit debug_marker_scope(class command_list& cmd) : _cmd(cmd) {}

    class command_list& _cmd;
};

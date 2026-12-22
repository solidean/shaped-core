#pragma once

#include <clean-core/container/fixed_vector.hh>
#include <clean-core/container/vector.hh>
#include <shaped-graphics/backends/webgpu/fwd.hh>
#include <shaped-graphics/backends/webgpu/webgpu_acceleration.hh>
#include <shaped-graphics/backends/webgpu/webgpu_binding_group_layout.hh>
#include <shaped-graphics/backends/webgpu/webgpu_common.hh>
#include <shaped-graphics/backends/webgpu/webgpu_readback.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/fwd.hh>

/// WebGPU implementation of sg::command_list: one WGPUCommandEncoder, handed out already recording.
///
/// **Passes are opened lazily and closed by whatever needs the encoder.**
/// WebGPU records compute work inside a compute pass and draws inside a render pass, while copies go on the encoder between passes.
/// So a dispatch opens a compute pass if none is open, and a copy closes one; the bound state is replayed when a pass opens, which is what makes the split invisible to sg.
/// A copy recorded inside a rendering scope closes the render pass and reopens it with every load op set to load, since the contents are now real.
///
/// There are no barriers: WebGPU tracks usage itself and transitions nothing sg can see.
/// **Except between two draws of one render pass**, which WebGPU does not order.
/// A draw touching what an earlier draw of the open pass wrote, or writing what one read, ends the pass, and the reopened one orders after it.
/// The pipeline's footprint says which draws write; vertex and index fetches count as reads.
class sg::backend::webgpu::webgpu_command_list final : public sg::command_list
{
public:
    webgpu_command_list(webgpu_context& ctx, sg::epoch created_in, wgpu_command_encoder encoder);

    // Auto-drops, with a warning, a list left neither submitted nor dropped.
    ~webgpu_command_list() override;

    /// Ends whichever pass is open, so the encoder can take a command of its own.
    /// A rendering scope stays logically open and reopens at its next draw, which counts the split and names `split_cause`.
    /// Every caller names what it ends the pass for, since any of them can be the one a split warning reports.
    void end_open_pass(cc::string_view split_cause, split_remedy remedy = split_remedy::record_outside_scope);

    /// Finishes the encoder into a command buffer; the list records nothing afterwards.
    [[nodiscard]] wgpu_command_buffer finish();

    /// Every recording path reaches WebGPU through these, so recording from another thread asserts rather than failing inside WebGPU.
    [[nodiscard]] WGPUCommandEncoder encoder() const;
    [[nodiscard]] WGPUComputePassEncoder compute_pass() const;
    [[nodiscard]] WGPURenderPassEncoder render_pass() const;

    webgpu_context& _ctx;
    bool _consumed = false;
    wgpu_command_encoder _encoder;
    wgpu_compute_pass _compute_pass;
    wgpu_render_pass _render_pass;

    /// Whether this list holds spans of the context's upload ring, which it releases at submit or drop.
    bool _holds_upload_ring = false;

    /// Readbacks recorded here, mapped after this list submits and cancelled if it is dropped.
    cc::vector<webgpu_readback> _pending_readbacks;

    /// Constant pages leased to this list, written just before it submits.
    cc::vector<webgpu_constant_page*> _constant_pages;

    /// Timestamp query sets leased by this list, resolved just before it submits.
    cc::vector<webgpu_query_lease*> _query_leases;

    /// One slot of a lease, where a pass writes a timestamp; `index` < 0 for none.
    struct query_slot
    {
        webgpu_query_lease* lease = nullptr;
        int index = -1;
    };
    /// WebGPU promises a pass's own beginning and end, and no point between passes, so a timestamp is one of those.
    /// Once this list recorded one, every pass it opens writes its end into a slot of its own.
    bool _is_timed = false;
    /// A timestamp recorded with no pass before it, which the next pass's beginning writes.
    query_slot _pending_begin;
    /// The end slot of the open pass.
    query_slot _open_pass_end;
    /// The end slot of the pass that ended last, which a timestamp recorded next takes as its own.
    /// Any command of the encoder itself, a copy, clears it, since that runs after the pass ends.
    mutable query_slot _last_pass_end;

    /// The timestamp writes of a pass about to open, or null where it writes none.
    [[nodiscard]] WGPUPassTimestampWrites const* pass_timestamp_writes(WGPUPassTimestampWrites& storage);
    /// Writes the pending beginning in an empty pass of its own, where no pass came to take it.
    void flush_pending_begin();

    /// Every resource this list names, kept alive until it submits: a transient handle can leave scope before then.
    cc::vector<std::shared_ptr<void const>> _keep_alive;

    /// The buffers and textures this list reads or writes, which submit brings any queued stream into ahead of it.
    cc::vector<void const*> _touched;

    /// Keeps `resource` alive until submit and counts it as touched.
    void touch(sg::raw_buffer_handle const& resource)
    {
        _touched.push_back(resource.get());
        _keep_alive.push_back(resource);
    }
    void touch(sg::raw_texture_handle const& resource)
    {
        _touched.push_back(resource.get());
        _keep_alive.push_back(resource);
    }

    /// Touches everything a bound group names.
    void touch_group(sg::binding_group const& group);

    /// The acceleration-pool regions this list wrote, with the pool buffer each went into.
    cc::vector<acceleration_pool_write> _pool_writes;

    /// The pool generation every write in `_pool_writes` was last brought forward to, so a list whose pool has not
    /// grown since skips the walk.
    u64 _pool_writes_generation = 0;

    /// Copies every region this list wrote into an older pool buffer forward into the current one, ending the open pass to do so.
    /// Whatever records against the pool calls it first, and submit calls it last, so no write is lost to a growth.
    void bring_pool_writes_forward();

    /// The arguments of one build kernel dispatch, `a` to `d` as the kernel names them.
    struct acceleration_kernel_args
    {
        u32 words[16] = {};
    };

    /// One read-only storage input of a build kernel, the part of `buffer` it reads.
    /// `offset` must be a multiple of 256 and `size` of 4, which is what lets a range start anywhere in a large buffer.
    struct acceleration_kernel_input
    {
        WGPUBuffer buffer = nullptr;
        u64 offset = 0;
        u64 size = 0;
    };

    /// Dispatches `kernel` over `item_count` items, splitting past WebGPU's per-dimension group limit.
    /// `inputs` are bound at bindings 2 to 4; one with a null buffer is left unused.
    void record_acceleration_kernel(acceleration_kernel kernel,
                                    acceleration_kernel_args args,
                                    u32 item_count,
                                    cc::span<acceleration_kernel_input const> inputs = {});

    /// Reorders a region's `record_count` records of `record_units` each by the Morton code of their box centers, so
    /// the tree built over them next groups primitives that lie together.
    /// `record_kind` is what write_leaves calls them: 0 triangles, 1 boxes, 2 instances.
    /// Records carry their own indices, so a hit reports the same ones whatever order the sort leaves.
    /// A count below a small threshold, or past what one scratch binding holds, keeps the caller's order.
    void record_spatial_sort(u32 record_kind, u32 first_record_unit, u32 record_units, u32 record_count);

    /// The first unit of a new pool region of `units`, with this list's older writes already brought forward.
    [[nodiscard]] u32 allocate_acceleration_region(isize units);

    /// Where a BLAS's records went.
    struct blas_region
    {
        u32 unit = 0;
        u32 units = 0;
    };
    /// Records a BLAS build, into a new region, or into `refit`'s own, which the same counts lay out alike.
    [[nodiscard]] blas_region record_blas_triangles(cc::span<sg::blas_triangles const> geometries,
                                                    sg::accel_build_flags flags,
                                                    sg::blas const* refit);
    [[nodiscard]] blas_region record_blas_aabbs(cc::span<sg::blas_aabbs const> geometries,
                                                sg::accel_build_flags flags,
                                                sg::blas const* refit);

    /// Records the copy of `cpu_part` into the start of the region at `unit`, and remembers the region as written.
    void write_acceleration_region(u32 unit, isize units, cc::span<u32 const> cpu_part);

    /// A readback of the whole acceleration pool as it stands after this list, for tests of the polyfill's layout.
    [[nodiscard]] sg::bytes_future download_acceleration_pool();

    // What bind_* set up, replayed whenever a pass opens.
    // The pipelines and groups are owning references, since a caller may drop its handle before the replay.
    struct bound_state
    {
        webgpu_pipeline_layout const* layout = nullptr;
        wgpu_compute_pipeline compute_pipeline;
        wgpu_render_pipeline render_pipeline;
        cc::fixed_vector<wgpu_bind_group, sg::max_binding_groups> groups;

        // The reserved block — the inline constants as the caller last set them, then the bound groups' acceleration
        // roots — and the placement it was last bound at.
        cc::vector<byte> constants;
        bool constants_dirty = false;
        webgpu_constant_page* constants_page = nullptr;
        u32 constants_offset = 0;
        bool constants_bound = false;

        // Set when anything changed, or a pass opened, since the state was last applied: everything is bound again.
        bool needs_full_apply = true;

        // The bound pipeline's code writes print and assert records, so the epoch's window is read back.
        bool writes_debug = false;

        // A polyfilled geometry draw's buffers, which group 3 names where the layout holds them.
        webgpu_pipeline_layout::geometry_buffers geometry;
    };
    bound_state _compute;
    bound_state _raster;

    // What a draw orders against inside one pass, which WebGPU does not order for sg.
    // The bound raster groups and the pipeline's footprint say what each draw touches, the bound vertex and index buffers
    // what it fetches.
    // The group and the pipeline behind these pointers are held in `_keep_alive` from their bind.
    cc::fixed_vector<webgpu_binding_group const*, sg::max_binding_groups> _raster_group_objects;
    sg::impl::pipeline_footprint const* _raster_footprint = nullptr;
    // The bound raster pipeline's strip scan, null where it polyfills no geometry stage over strips.
    sg::compute_pipeline_handle _raster_strip_scan;

    // What draws of the open render pass read and wrote, by sg resource identity; ending the pass clears both.
    cc::vector<void const*> _pass_reads;
    cc::vector<void const*> _pass_writes;

    /// Ends the open pass where this draw touches what an earlier draw of it wrote, or writes what one read, then
    /// records what this draw reads and writes; `indexed` counts the index buffer as a read.
    void order_draw_within_pass(bool indexed);

    // The open rendering scope, kept so a copy in its middle can close and reopen it.
    bool _in_rendering_scope = false;

    // What ended the open scope's pass, and what to do about it, named when its next draw reopens it.
    cc::string_view _split_cause;
    split_remedy _split_remedy = split_remedy::record_outside_scope;
    struct color_attachment
    {
        wgpu_texture_view view;
        WGPURenderPassColorAttachment attachment = {};
    };
    cc::fixed_vector<color_attachment, sg::max_color_targets> _color_attachments;
    wgpu_texture_view _depth_view;
    WGPURenderPassDepthStencilAttachment _depth_attachment = {};
    bool _has_depth = false;
    tg::vec2i _target_size = tg::vec2i(0, 0);

    // Dynamic raster state, replayed on a reopen.
    struct viewport_state
    {
        float x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 1;
    };
    viewport_state _viewport;
    tg::aabb2i _scissor;
    u32 _stencil_reference = 0;
    WGPUColor _blend_constants = {0, 0, 0, 0};
    struct vertex_binding
    {
        WGPUBuffer buffer = nullptr;
        u64 offset = 0;
        u64 size = 0;
        void const* resource = nullptr; // the sg buffer, the identity a draw orders against
    };
    cc::fixed_vector<vertex_binding, sg::max_vertex_buffers> _vertex_buffers;
    WGPUBuffer _index_buffer = nullptr;
    void const* _index_resource = nullptr;
    WGPUIndexFormat _index_format = WGPUIndexFormat_Undefined;
    u64 _index_offset = 0;

    // The same two facts in sg's own vocabulary, for the alignment rule an indexed draw must satisfy — `_index_format`
    // above is already WebGPU's spelling of the width.
    // See sg::index_buffer_offset_alignment; every backend carries this check.
    sg::index_format _sg_index_format = sg::index_format::uint16;
    isize _index_view_offset_in_bytes = 0;
    u64 _index_size = 0;

    /// Opens the render pass from the stored attachments; `reopen` forces every load op to load.
    void open_render_pass(bool reopen);

    /// Opens a compute pass unless one is open.
    void open_compute_pass();

    /// Binds whatever of `state` is not yet bound on the open pass, the constants included.
    void apply_compute_state();
    void apply_raster_state();

    /// Writes the pending inline constants block into a page, or reuses the placement an unchanged block has.
    void place_constants(bound_state& state);

    /// Resolves the leased query sets and records their readback; runs just before the encoder finishes.
    void finalize_queries();

    /// Returns the leased query sets, resolved or not.
    void release_queries();

    /// Records a readback of a copy already recorded into `readback.staging`, returning its future.
    [[nodiscard]] sg::bytes_future record_readback(webgpu_readback readback,
                                                   cc::pinned_data<byte> destination,
                                                   cc::unique_function<bool(cc::span<byte const>)> deliver);

protected:
    void transition_texture_layout(sg::raw_texture_handle texture,
                                   sg::texture_layout layout,
                                   cc::optional<sg::subresource_range> const& range) override;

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

    // WebGPU clears a buffer to zero and nothing else, so any other word takes sg::command_list's upload.
    void copy_fill_buffer(sg::raw_buffer_handle const& dst, isize offset_in_bytes, isize size_in_bytes, u32 value) override;

    // Debug groups on the encoder, between passes; inside a rendering scope they record nothing, since the scope's
    // pass may end and reopen under them.
    void debug_marker_begin(cc::string_view name, bool inside_rendering) override;
    void debug_marker_end(bool inside_rendering) override;
    void debug_marker_insert(cc::string_view name, bool inside_rendering) override;

    // Bodies in webgpu_command_list.compute.cc.
    void compute_bind_pipeline(sg::compute_pipeline const& pipeline) override;
    void compute_bind_group(int group_index, sg::binding_group const& group) override;
    void compute_dispatch(int x, int y, int z) override;
    void compute_dispatch_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes) override;
    void compute_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) override;
    [[nodiscard]] u32 compute_declare_array_buffer_access(cc::string_view binding_name,
                                                          cc::span<sg::array_buffer_access const> elements) override;
    [[nodiscard]] u32 compute_declare_array_texture_access(cc::string_view binding_name,
                                                           cc::span<sg::array_texture_access const> elements) override;
    void withdraw_array_declaration(u32 id) override;

    // Bodies in webgpu_command_list.raster.cc.
    void raster_begin_rendering(sg::rendering_info const& info) override;
    void raster_end_rendering() override;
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
    void raster_set_stencil_reference(u32 reference) override;
    void raster_set_blend_constants(tg::vec4f constants) override;
    void raster_set_inline_constants(cc::span<byte const> data, cc::optional<isize> offset) override;
    void raster_draw(sg::draw_config const& config) override;
    // webgpu builds no mesh-shaded pipeline, so none is ever bound to draw
    void raster_draw_mesh_tasks(int, int, int) override { CC_UNREACHABLE("webgpu has no mesh stage"); }
    void raster_draw_mesh_polyfilled(sg::impl::mesh_polyfill_state const& polyfill, int x, int y, int z) override;
    void raster_draw_mesh_polyfilled_indirect(sg::impl::mesh_polyfill_state const& polyfill,
                                              sg::raw_buffer_handle const& args,
                                              isize offset_in_bytes,
                                              isize count) override;
    void raster_draw_mesh_tasks_indirect(sg::raw_buffer_handle const&, isize, isize) override
    {
        CC_UNREACHABLE("webgpu has no mesh stage");
    }
    void raster_draw_indexed(sg::draw_indexed_config const& config) override;
    void raster_draw_geometry_polyfilled(sg::impl::mesh_polyfill_state const& polyfill,
                                         sg::impl::geometry_polyfill_draw const& draw) override;
    void raster_draw_indexed_indirect(sg::raw_buffer_handle const& args, isize offset_in_bytes, isize count) override;

    // Bodies in webgpu_raytracing.cc.
    // The builds write the ray-query polyfill's pool; the ray-tracing pipeline has no webgpu form, so its seams assert.
    [[nodiscard]] bool raytracing_is_supported() const override { return true; }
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
    [[nodiscard]] sg::tlas_handle raytracing_build_tlas(cc::span<sg::tlas_instance const> instances,
                                                        sg::accel_build_flags flags,
                                                        sg::lifetime_scope scope) override;
    void raytracing_bind_pipeline(sg::raytracing_pipeline const& pipeline) override;
    void raytracing_bind_group(int group_index, sg::binding_group const& group) override;
    void raytracing_dispatch_rays(sg::raytracing_shader_table const& table,
                                  sg::raygen_index raygen,
                                  int width,
                                  int height,
                                  int depth) override;

    // Bodies in webgpu_query.cc.
    [[nodiscard]] bool query_timestamps_supported() const override;
    [[nodiscard]] sg::gpu_timestamp query_record_gpu_timestamp() override;

private:
    /// Stages `data` in the ring and holds the ring until this list submits or drops.
    [[nodiscard]] webgpu_upload_span stage_upload(cc::span<byte const> data, isize staged_size);
    /// One polyfilled mesh draw, of the grid `x, y, z`, or of the record of `dispatch_args` at `offset_in_bytes` of
    /// `args` where it is non-null.
    void draw_mesh_polyfilled(sg::impl::mesh_polyfill_state const& polyfill,
                              cc::fixed_array<int, 3> grid,
                              webgpu_buffer const* args,
                              isize offset_in_bytes);
    /// A compute form of a polyfill, seeing what the draw would: the raster state's groups and reserved block, which
    /// its layout holds at the same offsets, with `grid_threads` behind them where it reads a grid.
    [[nodiscard]] bound_state polyfill_half_of(sg::compute_pipeline const& pipeline,
                                               cc::optional<cc::fixed_array<u32, 4>> grid_threads);
};

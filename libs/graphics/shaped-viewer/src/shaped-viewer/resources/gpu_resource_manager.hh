#pragma once

#include <clean-core/bytes/hash128.hh>
#include <clean-core/common/utility.hh> // cc::move
#include <clean-core/container/map.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/memory/range_allocator.hh>
#include <sgl_modules/tracer.hh> // sv::shaders::tracer::instance_record
#include <shaped-graphics/binding/bindless_array.hh>
#include <shaped-graphics/fwd.hh>
#include <shaped-viewer/drawing/drawing_manager.hh>
#include <shaped-viewer/fwd.hh>
#include <shaped-viewer/impl/cache_owner.hh>
#include <shaped-viewer/resources/bindless_tables.hh>
#include <shaped-viewer/resources/instance_data.hh>
#include <shaped-viewer/resources/material_shader_cache.hh>
#include <shaped-viewer/resources/resource_managers.hh>
#include <shaped-viewer/scene/scene_item.hh>

/// How much follow-up GPU work the manager may record per epoch.
///
/// This is a *different* budget from the upload one, and conflating them is the usual mistake.
/// Bytes in flight are sg's to schedule (`ctx.stream.set_upload_ratio`, per-handle priorities, aging); what
/// this bounds is the work that runs *after* a resource has landed — mip generation today, compression later.
/// Leaving it unbounded is what produces the microstutter: a frame where forty textures finish at once would
/// otherwise record forty mip chains before it draws anything.
///
/// The unit is dispatches rather than milliseconds because it is the one the manager can count without
/// measuring: a level is one dispatch or one raster pass, and `sr::box_filter_mipmap_routine::level_count` says how many a
/// texture needs before committing to any of them.
struct sv::work_budget
{
    /// Dispatches per epoch; <= 0 disables follow-up work entirely, leaving every texture at its base level.
    i32 max_dispatches_per_epoch = 16;

    // Payload transfers are NOT budgeted here: they ride `ctx.stream`, whose copy actor paces them by its own windows
    // and orders them by the priority each acquire sets.
};

/// What the manager does with a resource once it has landed.
///
/// Generating mips is opt-in per manager rather than per acquire, because a caller who wants none wants none
/// for the whole scene, and one who wants them wants them for everything the budget can reach.
struct sv::texture_policy
{
    /// Fill the levels an acquire did not supply, through whichever mipmap routine the format admits.
    bool generate_mips = true;

    /// Replace an RGBA8 texture by its BC7 encoding once its chain is complete, at a quarter of the memory.
    ///
    /// The texture is sampled uncompressed until then, and keeps its `texture_id` across the swap.
    /// Applies only where the device has `sg::feature::texture_compression_bc`, and only from `compress_min_extent` up.
    bool compress = true;

    /// The smallest width and height worth compressing: below it a texture saves too little to be worth the encode.
    i32 compress_min_extent = 64;
};

/// Per-manager configuration for a whole scene's GPU resources.
/// The bindless tables they are bound through are module `tracer`'s, sized there (see resources/bindless_tables.hh).
struct sv::gpu_resource_manager_config
{
    manager_config meshes = {};
    manager_config quadrics = {};
    manager_config textures = {};
    manager_config attributes = {};
    texture_policy textures_policy = {};
    work_budget work = {};
};

/// A snapshot of the bindless tables, taken for one recording — `gpu_resource_manager::freeze()`'s return value.
///
/// Holding one means the manager is locked, so nothing can mint a descriptor that this snapshot would not
/// contain; it unlocks on destruction.
/// Several may be taken per epoch, one per recording, because sg only ever reclaims an element *not acquired
/// this epoch* — so indices another recording already handed to the GPU survive this one's mints.
///
/// `elements(table)` is what an op needs for `declare_array_texture_access` / `declare_array_buffer_access`:
/// sg logs and barriers every element of a bound array the code indexes and nobody declared, and the manager is
/// the only thing that knows which elements this epoch actually acquired.
/// Move-only; a moved-from snapshot is disarmed and unlocks nothing.
class sv::bound_resources
{
public:
    ~bound_resources();

    bound_resources(bound_resources&& rhs) noexcept;
    bound_resources(bound_resources const&) = delete;
    bound_resources& operator=(bound_resources const&) = delete;
    bound_resources& operator=(bound_resources&&) = delete;

    /// The immutable binding group to bind, covering every table the manager declares.
    [[nodiscard]] sg::binding_group_handle const& group() const { return _group; }

    /// The layout `group()` satisfies — what a pipeline composing the manager's tables as a group must be built over.
    [[nodiscard]] sg::binding_group_layout_handle const& layout() const;

    /// Every element index acquired in this epoch for `table`, in acquire order — the access declaration's input.
    /// Empty means the table is unused this epoch, which is a perfectly good thing to declare.
    [[nodiscard]] cc::span<u32 const> elements(bindless_table table) const;

    /// Declares this epoch's elements of every table as shader reads, for **every trace on `cmd` while the result lives**.
    ///
    /// sg covers and logs a bound array nobody declared, and a table nobody acquired from still has to be declared —
    /// as empty — rather than skipped.
    /// So this covers the whole group rather than the tables a caller believes it touched, which is the only version
    /// that cannot silently under-declare.
    /// A trace binding arrays of a table's family, but never `group()`, leaves its declaration unmet, which asserts when it dies.
    [[nodiscard]] declared_tables declare_raytracing_access(sg::command_list& cmd) const;

    /// The same, for **every compute dispatch on `cmd`** while the result lives — what a wavefront's kernels reading the
    /// tables need, declared once rather than per dispatch.
    /// A dispatch binding no table leaves the declarations dormant.
    [[nodiscard]] declared_tables declare_compute_access(sg::command_list& cmd) const;

    /// The same, for **every draw of the next rendering scope** while the result lives — what a raster pass's material
    /// pixel stage reading the tables needs.
    /// Declared before the scope opens, `cmd.raster.prepare_group` applies them ahead of it; the scope's end also ends them.
    [[nodiscard]] declared_tables declare_raster_access(sg::command_list& cmd) const;

private:
    friend class gpu_resource_manager;
    bound_resources(gpu_resource_manager& manager, sg::binding_group_handle group)
      : _manager(&manager), _group(cc::move(group))
    {
    }

    gpu_resource_manager* _manager = nullptr; // null = disarmed (moved-from)
    sg::binding_group_handle _group;
};

/// Every bindless table declared on one bind point of one command list, as `bound_resources::declare_*_access` made them.
/// In force while this lives: each op binding `bound_resources::group()` skips the element work once applied.
/// Move-only, and destroying it withdraws them all.
class sv::declared_tables
{
public:
    declared_tables() = default;

private:
    friend class bound_resources;
    cc::vector<sg::array_access_declaration> _declarations;
};

/// Where resource management comes together: the mesh, material and texture managers, the staging binding group
/// their views are bound through, and one `sg::bindless_array` per declared table.
///
/// One per scene; passed to `sv::view_renderer::execute` / `sv::viewer_renderer::execute`.
/// Everything shares the context it is created with, which must outlive it.
///
/// **`advance_to` is the caller's to run, and it is keyed on the epoch rather than on the frame.**
/// It is idempotent: a call for an epoch already reached does nothing, so every window's draw path may call it
/// and whichever gets there first pays.
/// That is what makes several windows — drawing at different rates, into one context — correct without any of
/// them owning the tick.
///
/// **The arrays are private, and every acquire goes through here.**
/// That is what makes the lock enforceable at all: an array cannot refuse an acquire on behalf of its siblings,
/// because the invariant spans the whole group.
///
/// **Nothing sv binds is pinned.**
/// Every index a hit reads — a mesh's buffers, an attribute's, a texture's, the parameter block's own — is acquired for the
/// epoch that records with it, which is what makes the access declaration correct by construction rather than by remembering.
/// `pin_texture` / `pin_buffer` are still here for an index that must outlive its epoch, and the type system is what keeps the
/// two apart: a `sg::bindless_index` cannot be written where a `sg::bindless_element_handle` is wanted.
///
/// The lock is sound but conservative, and it is not what makes an index valid.
/// What keeps a live index from being reassigned is sg's reclaim rule — a full array reclaims only indices *not
/// acquired this epoch*, and never a pinned one — which is structural and needs no lock.
/// The lock covers one narrower hazard: binding a snapshot taken before your mint.
/// Two things are known-open:
/// the lock *prohibits* where a mint-generation stamp recorded in `bound_resources` would *verify* (issue: debt-sv-bindless-lock-generation-stamp);
/// and it is global where the hazard is per-recording, so a routine acquiring mid-recording is refused rather
/// than told to re-snapshot and rebind (issue: debt-sv-bindless-lock-per-recording).
/// Geometry uploaded for one epoch, for a mesh placed with `mesh_lifetime::frame`.
/// Its buffers are transient, so nothing here outlives the epoch it was made in.
/// Always indexed, as a pooled mesh is: a raw triangle list gets the indices 0, 1, 2, … of its own.
struct sv::frame_mesh
{
    cc::hash128 hash;
    /// the positions, and behind them the previous ones where the geometry has them
    sg::buffer<tg::pos3f> vertices;
    isize vertex_count = 0;
    /// where the previous positions start in `vertices`: 0, the positions themselves, for a mesh that holds its shape
    u32 previous_base_vertex = 0;
    sg::buffer<u32> indices;
    /// The same indices as a raster frame binds them to draw the mesh, a buffer of their own: `indices` is in the bindless tables,
    /// and on dx12 a buffer uploaded this frame and read both through them and as the index buffer inside one pass was refused its barrier.
    sg::buffer<u32> draw_indices;
    isize triangle_count = 0;
    sg::blas_handle blas; // null until a trace asks for it
};

class sv::gpu_resource_manager
{
public:
    /// Creates the four managers, the staging group over module `tracer`'s bindless layout, and one array per table.
    [[nodiscard]] static gpu_resource_manager create(sg::context& ctx, gpu_resource_manager_config const& cfg = {});

    /// The context every manager here records into.
    [[nodiscard]] sg::context& context() const { return *_ctx; }

    /// Reclaim and advance to epoch `e`, if not already there.
    ///
    /// `e` must not be behind the epoch already reached: a stale window handing in an older one would run a full eviction pass
    /// and walk `_epoch` backwards.
    /// Whether clamping would be better than refusing is unsettled, so this asserts rather than deciding it quietly.
    ///
    /// Evicts what the budgets say to evict — judged against the just-finished epoch's usage, so the work about
    /// to be recorded keeps its working set — and clears the per-table acquired-element lists.
    /// Must not be called while frozen: an epoch advance under a live snapshot would invalidate the very indices
    /// that snapshot was taken for.
    void advance_to(sg::epoch e);

    [[nodiscard]] sg::epoch current_epoch() const { return _epoch; }

    /// The element index for `view` in `table` **this epoch**, minted on a miss.
    /// The view's dimension must match the table's, and the manager must not be locked.
    /// Never store the result where it outlives the epoch — `pin_texture` is what that needs.
    [[nodiscard]] sg::bindless_index acquire_texture(bindless_table table, sg::raw_view const& view);

    /// The same, for the byte-address buffer table.
    [[nodiscard]] sg::bindless_index acquire_buffer(sg::raw_view const& view);

    /// A shared hold on `view`'s element in `table`, whose index stays true until the last handle dies.
    /// This is the index that may be written into GPU memory outliving the epoch — a material buffer above all.
    /// Pinning does not require the manager to be unlocked: it mints no descriptor a bound snapshot could miss
    /// when the element is already resident, and when it is not, the caller is by definition not recording
    /// against it yet.
    [[nodiscard]] sg::bindless_element_handle pin_texture(bindless_table table, sg::raw_view const& view);

    /// The same, for the byte-address buffer table.
    [[nodiscard]] sg::bindless_element_handle pin_buffer(sg::raw_view const& view);

    /// The texture_id for `texture.hash`, resident from a prior acquire (O(1)), or a freshly uploaded one.
    ///
    /// Prefer this over reaching `textures` directly: it also queues whatever follow-up work the policy asks for, which is
    /// what `record_pending_work` later drains at a bounded rate.
    [[nodiscard]] texture_id acquire_texture(texture_data const& texture);

    /// Refuses acquires until `unlock`.
    ///
    /// The pair is deliberately available raw, for a caller whose recording does not nest the way `freeze`'s
    /// scope does; `freeze` is the same thing with the unlock attached.
    void lock();
    void unlock();
    [[nodiscard]] bool is_locked() const { return _locked; }

    /// Locks, snapshots the group, and unlocks when the returned value dies — the form to reach for.
    /// A clean snapshot is the cached handle, so freezing an unchanged working set costs nothing.
    [[nodiscard]] bound_resources freeze();

    /// `freeze`, failing rather than throwing when the snapshot cannot be minted — descriptor-heap exhaustion — and then left unlocked.
    /// The form for a frame's own traces: a failed snapshot declines that trace instead of tearing the frame down.
    [[nodiscard]] cc::result<bound_resources> try_freeze();

    /// Records whatever follow-up work this epoch's budget allows, oldest request first.
    ///
    /// Must be called with a command list the caller submits, and before the work that reads those resources —
    /// a texture whose mips are generated after the trace that sampled it gains nothing this frame.
    /// What does not fit stays queued for a later epoch, which is exactly the microstutter guard: the queue
    /// drains at a bounded rate rather than all at once.
    /// Returns how many dispatches it recorded.
    i32 record_pending_work(sg::command_list& cmd);

    /// How many resources are still waiting for their follow-up work.
    [[nodiscard]] isize pending_work_count() const { return _pending.size(); }

    /// Blocks until every queued transfer has landed, then finishes them all.
    ///
    /// For a caller that needs residency before it can proceed and has no frame loop to wait for — a test tracing a
    /// scene it just built, or a tool doing one pass over an asset.
    /// A viewer never calls this: it lets the transfers run at their own pace, and a placeholder covers the gap.
    void wait_for_pending_uploads();

    /// How many payloads are still in flight, across every manager.
    [[nodiscard]] isize settling_count() const
    {
        return meshes.settling_count() + quadrics.settling_count() + attributes.settling_count()
             + textures.settling_count();
    }

    /// `r` resolved down to ids — the durable half of what a generated shader reads per instance.
    ///
    /// `layout` must be the one `generate_material_shader` produced for `r`, since it is what the generated shader reads
    /// the block at — a block laid out against a different one is read at the wrong offsets.
    /// It is taken as a layout rather than as the permutation so that resolving a block never forces its compile.
    ///
    /// This is where the chain resolves: a constant is copied out, a mesh-sourced attribute is uploaded through `attributes`,
    /// and a sampled texture is named by an already-resident `texture_id`.
    /// No bindless index is minted here — the block's bytes are this epoch's, and `describe_instance` is what builds them.
    ///
    /// Content-cached on `r.parameter_key`, so re-acquiring an unchanged mesh every frame is a lookup.
    /// Nothing is evicted, and a record is ids and tens of bytes.
    /// The key holds texture and attribute ids, so each eviction and re-upload of one a material reads mints a new record, and the old one stays, naming a dead id nothing reads.
    [[nodiscard]] instance_id acquire_instance(resolved_material const& r, material_parameter_layout const& layout);

    /// Whether `id` names a record this manager minted.
    [[nodiscard]] bool contains_instance(instance_id id) const;

    /// The record `id` names, which must be resident.
    [[nodiscard]] instance_record const& get_instance(instance_id id) const;

    /// How many distinct parameter blocks have been resolved.
    [[nodiscard]] isize instance_count() const { return _instances.size(); }

    /// The pool every parameter block lives in, each at its record's `param_offset`, empty until the first block.
    /// Replaced by a larger one when it fills, so read it per frame rather than keeping it.
    [[nodiscard]] sg::buffer<byte> const& parameter_pool() const { return _param_pool; }

    /// The bytes of `r`'s parameter block, for THIS epoch — what `describe_instance` uploads.
    ///
    /// Public because the layout is a contract rather than an internal detail: a caller packing several blocks into one buffer
    /// itself needs exactly this, and it is what a test can check without reading GPU memory back.
    /// Every descriptor and texture index it writes is acquired here, so calling it is what puts those elements into this
    /// epoch's access declaration.
    [[nodiscard]] cc::vector<byte> build_instance_parameters(instance_record const& r);

    /// The textures `id`'s texture slots name this epoch, in slot order: what the bound raster mode binds as a material's `sv_textures`.
    /// A texture still arriving, or one that failed, is its placeholder, as in the parameter block.
    [[nodiscard]] cc::vector<sg::texture_2d> instance_textures(instance_id id);

    /// The GPU record for one scene item: where its material parameters live, and where its geometry does.
    ///
    /// A view uploads one of these per item and the closest-hit reaches everything it needs from the instance index, rather than
    /// the trace binding one mesh's buffers globally.
    /// Both ids must be resident.
    ///
    /// The block is rebuilt for this epoch and uploaded on `cmd` if it changed, so this must be called on the list that
    /// traces with it and before `freeze()` — every index it returns is minted here.
    /// The buffer it is uploaded into is the record's own and persistent, which is what lets an unchanged working set leave
    /// the staging group clean and its snapshot cached.
    /// That persistence is required: a fresh transient buffer per frame re-minted the whole bindless table on every
    /// trace, and exhausted the descriptor heap within a second of `interactive-showcase-manual-test`.
    [[nodiscard]] shaders::tracer::instance_record describe_instance(sg::command_list& cmd,
                                                                     mesh_id mesh,
                                                                     instance_id instance);

    /// The same for a quadric batch.
    ///
    /// `vertices` names the batch's PRIMITIVE buffer rather than a position buffer, which is what the intersection shader reads
    /// by the primitive index; the field means "the geometry buffer this instance reads" either way.
    /// `indices` is the stand-in, since a quadric indexes nothing — the field still has to name something the bound snapshot
    /// covers.
    [[nodiscard]] shaders::tracer::instance_record describe_instance(sg::command_list& cmd,
                                                                     quadric_set_id set,
                                                                     instance_id instance);

    /// Whether every attribute `instance`'s parameter block reads has landed.
    ///
    /// Until then the instance shades through the fallback hit group, which reads no attributes and no parameter block.
    /// Binding an attribute buffer a stream is still filling would make the trace's list wait for the whole transfer.
    [[nodiscard]] bool attributes_resident(instance_id instance);

    /// `data`'s payloads named by id, as the `sv::resident_mesh` a scene item is placed from.
    ///
    /// The result is remembered ON `data` — see `sv::impl::mesh_gpu_slot` — so the reference is into the mesh's own
    /// cache and lives as long as it does, or until it is placed against a different manager.
    /// A repeat placement is then a pointer compare rather than a hash lookup per payload, and it refreshes
    /// `mesh::is_ready` on the way through.
    ///
    /// Geometry, every geometric attribute and every texture is acquired through the manager it belongs to, keyed by the content
    /// hash the payload already carries — so calling this every frame with an unchanged `mesh` is lookups rather than
    /// uploads.
    /// A `per_instance` attribute is one value for the whole mesh, so it stays bytes and acquires nothing.
    /// The name, transform, material, flags and the geometry's summary come across unchanged.
    [[nodiscard]] sv::resident_mesh const& create_mesh(sv::mesh const& data);

    /// Everything placing `mesh` in a scene costs, as one `scene_item`: its material resolved against it, and the parameter
    /// block that resolution fills acquired.
    ///
    /// The three fields have to come from ONE resolution — the block is filled at the layout the permutation's shader
    /// reads at — which is why this is a single call rather than three the caller sequences.
    /// A mesh naming `material_id::invalid` draws with `sv::default_material`, so a mesh always draws.
    /// Every step is content-keyed, so re-adding an unchanged mesh every frame is lookups rather than uploads.
    ///
    /// The material library is the process-wide one `sv::acquire_material_library` answers with, and must carry the
    /// material the mesh names.
    [[nodiscard]] scene_item acquire_scene_item(sv::resident_mesh const& mesh);

    /// The same, from CPU bytes: `create_mesh` followed by the resolution above.
    /// This is what the simple path costs, and every step of it is a lookup once the payloads are resident.
    [[nodiscard]] scene_item acquire_scene_item(sv::mesh const& mesh);

    /// The same for a mesh placed with `mesh_lifetime::frame`: the material resolved, attributes and textures acquired as resident,
    /// and the geometry carried on the item rather than acquired, for the renderer to upload with `acquire_frame_mesh`.
    [[nodiscard]] scene_item acquire_frame_scene_item(sv::mesh const& mesh);

    /// `geometry` uploaded for this epoch: into transient buffers on `cmd`, with its BLAS built there when `build_blas` says so.
    ///
    /// Deduplicated by content, the previous positions included, within the epoch, so a mesh placed in several views, or resolved twice for one trace, uploads once.
    /// The cache empties when the epoch advances, which is when the transient buffers die.
    /// The reference holds until the next call.
    [[nodiscard]] frame_mesh const& acquire_frame_mesh(sg::command_list& cmd,
                                                       triangle_geometry const& geometry,
                                                       bool build_blas);

    /// The instance record for a frame mesh: its own buffers, never a placeholder's, since it never streams.
    [[nodiscard]] shaders::tracer::instance_record describe_instance(sg::command_list& cmd,
                                                                     frame_mesh const& mesh,
                                                                     instance_id instance);

    /// `data`'s primitives and attributes named by id, as the `sv::resident_quadric_set` a scene item is placed from.
    ///
    /// `data` must hold at least one primitive: an empty batch has no BLAS to build, and `scene_ref::add_quadrics`
    /// filters one out before it ever reaches here rather than letting a caller trip this.
    ///
    /// The quadric counterpart of `create_mesh`, and the same contract: the result is remembered ON `data` (see
    /// `sv::impl::quadric_set_gpu_slot`), every payload is acquired by the content hash it already carries, and a cached id
    /// whose record was evicted is re-acquired from the bytes rather than trusted.
    [[nodiscard]] sv::resident_quadric_set const& create_quadric_set(sv::quadric_set const& data);

    /// Everything placing a quadric batch in a scene costs, as one `scene_item`.
    ///
    /// The counterpart of the mesh overloads, and the same one-resolution rule: the material is resolved against the BATCH, so
    /// the permutation it yields is the quadric spelling and carries an intersection shader.
    [[nodiscard]] scene_item acquire_scene_item(sv::resident_quadric_set const& set);

    /// The same, from CPU bytes: `create_quadric_set` followed by the resolution above.
    [[nodiscard]] scene_item acquire_scene_item(sv::quadric_set const& set);

    /// The layout of the staging group every bindless table is bound through.
    /// A pipeline that traces against those tables composes this as one of its groups, which is what makes the
    /// manager's contract a schema rather than a set of names a shader has to rediscover.
    [[nodiscard]] sg::binding_group_layout_handle const& bindless_layout() const;

    /// Whether this manager has bindless tables at all: false on a device without `sg::feature::binding_arrays`.
    /// Without them every acquire answers 0, and only the bound raster mode, which binds the pools themselves, can draw.
    [[nodiscard]] bool has_bindless_tables() const { return !_tables.empty(); }

    /// How many elements `table` holds.
    [[nodiscard]] u32 table_capacity(bindless_table table) const;

    mesh_manager meshes;
    quadric_manager quadrics;
    texture_manager textures;
    attribute_manager attributes;

    /// Every acquired drawing set and the atlas they live in; needs no device until a job uploads it.
    drawing_manager drawings;

    /// One generated hit group per material permutation, compiled for the manager's context.
    ///
    /// It lives here rather than next to the render path because a permutation is acquired where a mesh is *authored*
    /// — `scene_ref::add_mesh` resolves the material and needs the layout back in the same breath — and this is the
    /// one per-scene cache every other resource already hangs off.
    material_shader_cache shaders;

    gpu_resource_manager(gpu_resource_manager&&) noexcept = default;
    gpu_resource_manager(gpu_resource_manager const&) = delete;
    gpu_resource_manager& operator=(gpu_resource_manager const&) = delete;
    gpu_resource_manager& operator=(gpu_resource_manager&&) = delete;

private:
    friend class bound_resources;

    /// Whether every id `m` names still resolves to a record here — which is a different question from whether those
    /// records have arrived, and the one a cached placement has to ask first.
    ///
    /// An eviction retires an id for good: a later acquire of the same content mints a new one.
    /// So a `mesh::cache` naming an evicted resource must be rebuilt rather than believed, and this is what says so.
    [[nodiscard]] bool _is_live(sv::resident_mesh const& m);

    /// Whether every resource `m` names has reached the GPU — what `mesh::is_ready` is a snapshot of.
    /// A texture counts as arrived at `base_resident`: it is sampleable, and the rest of its chain is quality.
    [[nodiscard]] bool _is_resident(sv::resident_mesh const& m);

    /// Advances every texture whose pixels landed, and queues the mip work each newly-sampleable one asks for.
    void _collect_textures();

    /// Queues mip generation for whichever of `landed` supplied fewer levels than its shape allows.
    void _queue_mip_work(cc::span<texture_id const> landed);

    /// The 1x1 texture a slot samples while its own is still arriving, created on first use per (texel, format).
    ///
    /// Per format as well as per color because an sRGB view decodes what it reads: the same factor has to be STORED
    /// differently to come back the same, and a placeholder that ignored that would be visibly off.
    [[nodiscard]] sg::texture_2d const& _placeholder_texture(tg::vec4f texel, sg::pixel_format format);

    /// One entry per table, indexed by `bindless_table`.
    struct table_entry
    {
        bindless_table table = bindless_table::textures_2d;
        sg::bindless_array array;
        cc::vector<u32> acquired; ///< the element indices acquired this epoch, for the access declaration

        /// The stamp each element was last recorded under, one entry per element of `array`.
        /// This is what makes "is it in `acquired` already?" a compare rather than a scan of a list that grows all epoch.
        /// A stamp rather than a bitset because the per-epoch reset is then free — bumping `_record_stamp` is the reset.
        cc::vector<u64> recorded_in;
    };

    gpu_resource_manager(sg::context& ctx,
                         mesh_manager meshes,
                         quadric_manager quadrics,
                         texture_manager textures,
                         attribute_manager attributes,
                         material_shader_cache shaders,
                         sg::staging_binding_group_handle group,
                         cc::vector<table_entry> tables,
                         texture_policy texture_policy,
                         work_budget work_budget);

    /// Rebuilds `r`'s parameter block for THIS epoch and uploads it if it changed, allocating its range on first use.
    ///
    /// Shared by both `describe_instance` overloads, because the block is the material's and has nothing to do with which
    /// geometry reads it.
    void _upload_parameters(sg::command_list& cmd, instance_record& r);

    /// The bindless index a descriptor or texture slot names this epoch, acquired: a texture still arriving names its placeholder.
    [[nodiscard]] u32 _slot_index(instance_slot const& slot);

    /// The texture a texture slot names this epoch: its placeholder while it arrives, magenta once it failed.
    [[nodiscard]] sg::texture_2d const& _slot_texture(instance_slot const& slot);

    /// Whether every id `set` names still resolves, and whether all of it has landed — the quadric counterparts of the
    /// mesh forms, and the same reason they exist: a cached slot is verified rather than believed.
    [[nodiscard]] bool _is_live(sv::resident_quadric_set const& set);
    [[nodiscard]] bool _is_resident(sv::resident_quadric_set const& set);

    /// Whether `id` is already queued for follow-up work, so a re-acquire does not queue it twice.
    [[nodiscard]] bool _is_pending(texture_id id) const;

    /// Notes `index` as in use this epoch, for the access declaration; already-present indices are skipped.
    void _record(table_entry& t, u32 index);

    /// The array for `table`, or null if the table was not declared.
    [[nodiscard]] sg::bindless_array* _array_of(bindless_table table);
    [[nodiscard]] sg::bindless_array const* _array_of(bindless_table table) const;

    [[nodiscard]] sg::bindless_index _acquire(bindless_table table, sg::raw_view const& view);
    [[nodiscard]] sg::bindless_element_handle _pin(bindless_table table, sg::raw_view const& view);

    sg::staging_binding_group_handle _group;

    cc::vector<table_entry> _tables;

    /// One resource waiting for its post-load step, in request order.
    /// A texture whose record is gone by the time its turn comes is skipped: eviction is the answer to
    /// "was this still wanted".
    enum class work_kind : u8
    {
        /// fill the levels the upload did not supply
        mips,
        /// encode the complete chain to BC7 and swap it in
        compress,
    };

    struct pending_work
    {
        texture_id texture = texture_id::invalid;
        work_kind kind = work_kind::mips;
        i32 dispatches = 0; ///< what it will cost, counted when it was queued
    };
    cc::vector<pending_work> _pending;

    /// Queues `id`'s compression when the policy, the device and the texture all allow it.
    void _queue_compression(texture_id id);

    /// Encodes every level of `id` into a new BC7 texture and swaps it in; false while the encoder is not ready.
    [[nodiscard]] bool _compress(sg::command_list& cmd, texture_id id);

    /// Every resolved parameter block, indexed by `instance_id`, plus the `parameter_key` index onto it.
    cc::vector<instance_record> _instances;
    cc::map<cc::hash128, instance_id> _instances_by_key;

    /// Every parameter block, each a range at its record's `param_offset`, read as `bytes` through one bindless slot or one bound buffer.
    /// Records are never evicted, so ranges are never freed.
    /// A full pool is replaced by a larger one and its generation bumped; each block uploads again from its `uploaded` bytes.
    /// No GPU copy carries the old one over, since blocks this list already uploaded would land in it after the copy.
    sg::buffer<byte> _param_pool;
    cc::range_allocator _param_ranges;
    u64 _param_pool_generation = 1;

    /// A range of `bytes` in the parameter pool, growing it when none fits.
    [[nodiscard]] isize _allocate_parameters(isize bytes);

    texture_policy _texture_policy;
    work_budget _work_budget;

    /// The context every manager here was built over — needed for the placeholders, which are created on demand from
    /// a path that has no command list of its own to reach one through.
    /// A pointer rather than a reference so the type stays movable, which `create` returns by value.
    sg::context* _ctx = nullptr;

    /// This epoch's frame meshes by their geometry's content hash, cleared by `advance_to`.
    /// A mesh every view acquires again is found in O(1), however many frame meshes the epoch holds.
    cc::map<cc::hash128, frame_mesh> _frame_meshes;

    /// keyed on the packed texel and the format it is stored in; never evicted, since one 1x1 costs nothing to keep
    cc::map<u64, sg::texture_2d> _placeholder_textures;

    sg::epoch _epoch = sg::epoch(0);

    /// Bumped every time the epoch advances, and compared against `table_entry::recorded_in`.
    /// Its own counter rather than `_epoch` because a manager records before its first `advance_to`, and a zero-initialized
    /// stamp must not read as "already recorded" — so live values start at 1.
    u64 _record_stamp = 1;
    bool _locked = false;

    /// What a placed mesh or quadric set records as its manager, and compares on its next placement.
    impl::cache_owner _owner = impl::next_cache_owner();
};

#include "gpu_resource_manager.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/log.hh>
#include <clean-core/common/utility.hh> // cc::memcmp
#include <sgl_modules/tracer.hh>        // the manager's group is module tracer's `binding bindless`
#include <shaped-graphics/binding/staging_binding_group.hh>
#include <shaped-graphics/command_list/command_list.hh>
#include <shaped-graphics/context/context.hh>
#include <shaped-rendering/box_filter_mipmap_routine.hh>
#include <shaped-rendering/compression/bc_compress_routine.hh>
#include <shaped-rendering/raster_box_filter_mipmap_routine.hh>
#include <shaped-viewer/material/impl/material_hash.hh> // impl::add_sampler, which skips the sampler's padding
#include <shaped-viewer/material/material_library.hh>
#include <shaped-viewer/material/resolve.hh>
#include <shaped-viewer/material/shader_generator.hh>
#include <shaped-viewer/resources/resource_data.hh>
#include <shaped-viewer/scene/mesh.hh>
#include <shaped-viewer/scene/mesh_attribute.hh>
#include <shaped-viewer/scene/resident_mesh.hh>
#include <typed-geometry/scalar/scalar.hh> // tg::pow

namespace sv
{
namespace
{
/// One constant read back as up to four floats, for seeding a placeholder.
/// Anything that is not f32 comes back white: a placeholder is a stand-in, and guessing at an integer encoding would
/// be a worse answer than a neutral one.
[[nodiscard]] tg::vec4f constant_as_vec4(cc::span<byte const> bytes, attribute_format format)
{
    auto out = tg::vec4f(1, 1, 1, 1);
    if (format.scalar != scalar_type::f32)
        return out;

    auto const floats = bytes.try_reinterpret_as<f32 const>();
    if (!floats.has_value())
        return out;

    auto const count = cc::min(isize(4), floats.value().size());
    for (auto i = isize(0); i < count; ++i)
        out[int(i)] = floats.value()[i];
    return out;
}

/// What a texture that will never arrive is drawn as.
///
/// Opaque magenta, and not the attribute's own placeholder texel: a load that failed must not look like one that
/// succeeded with the material's defaults, or the only report of it is a log line nobody reads.
constexpr tg::vec4f k_failed_texel = tg::vec4f(1, 0, 1, 1);

/// The texel a 1x1 placeholder for `a` must hold for the shader to compute the material's own factor from it.
///
/// Both directions are undone here rather than approximated: the swizzle says which CHANNEL each component is read
/// from, and the transform says what is done to it after — so the texel is the factor pushed back through both.
/// A normal map's placeholder therefore comes out as (0.5, 0.5, 1), which is what decodes to the default normal.
[[nodiscard]] tg::vec4f placeholder_texel_for(resolved_attribute const& a)
{
    CC_ASSERT(a.sample != nullptr, "a placeholder texel is only meaningful for a sampled attribute");

    auto const desired = constant_as_vec4(a.fallback_constant, a.format);
    auto const& transform = a.sample->transform;
    auto const& swizzle = a.sample->swizzle;

    // Opaque white to start: a channel the swizzle never reads is never sampled through this slot.
    auto texel = tg::vec4f(1, 1, 1, 1);
    for (auto i = 0; i < a.format.component_count(); ++i)
    {
        auto const scale = transform.scale[i];
        auto const value = scale != 0.0f ? (desired[i] - transform.bias[i]) / scale : 0.0f;

        // zero and one name no channel, so there is nothing to put anywhere for them.
        if (auto const channel = swizzle.components[i]; channel <= texture_channel::a)
            texel[int(channel)] = value;
    }
    return texel;
}

/// The object-space box around a geometry's positions, empty when it has none.
///
/// A summary the GPU mesh keeps, since once the positions are only on the GPU nothing else can answer a framing question.
/// Only the fallback: a `mesh` that already carries a box — every glTF one does, since the format states it per
/// accessor — keeps it rather than paying this scan.
[[nodiscard]] cc::optional<tg::aabb3f> bounds_of(triangle_geometry const& g)
{
    auto const positions = g.positions.span();
    if (positions.empty())
        return {};

    auto box = tg::aabb3f(positions[0], positions[0]);
    for (auto const& p : positions)
        for (auto i = 0; i < 3; ++i)
        {
            box.min[i] = cc::min(box.min[i], p[i]);
            box.max[i] = cc::max(box.max[i], p[i]);
        }
    return box;
}
} // namespace

bound_resources::~bound_resources()
{
    if (_manager != nullptr)
        _manager->unlock();
}

bound_resources::bound_resources(bound_resources&& rhs) noexcept : _manager(rhs._manager), _group(cc::move(rhs._group))
{
    rhs._manager = nullptr;
}

sg::binding_group_layout_handle const& bound_resources::layout() const
{
    CC_ASSERT(_manager != nullptr, "a moved-from bound_resources names no manager");
    return _manager->bindless_layout();
}

namespace
{
/// Declares every table's elements of this epoch as shader reads, through whichever scope's pair of calls `scope` is.
template <class Scope, class Tables>
void declare_tables(Scope& scope, Tables const& tables, cc::vector<sg::array_access_declaration>& declared)
{
    auto buffers = cc::vector<sg::array_buffer_access>();
    auto textures = cc::vector<sg::array_texture_access>();

    for (auto const& t : tables)
    {
        if (t.table == bindless_table::buffers)
        {
            buffers.clear();
            for (auto const e : t.acquired)
                buffers.push_back({.index = i32(e), .access = sg::access_flag::shader_read});
            declared.push_back(scope.declare_array_buffer_access(buffer_array(), buffers));
            continue;
        }

        textures.clear();
        for (auto const e : t.acquired)
            textures.push_back(
                {.index = i32(e), .access = sg::access_flag::shader_read, .layout = sg::texture_layout::shader_texture});
        declared.push_back(scope.declare_array_texture_access(texture_array_of(t.table), textures));
    }
}
} // namespace

declared_tables bound_resources::declare_raytracing_access(sg::command_list& cmd) const
{
    CC_ASSERT(_manager != nullptr, "a moved-from bound_resources names no manager");
    auto declared = declared_tables();
    declare_tables(cmd.raytracing, _manager->_tables, declared._declarations);
    return declared;
}

declared_tables bound_resources::declare_compute_access(sg::command_list& cmd) const
{
    CC_ASSERT(_manager != nullptr, "a moved-from bound_resources names no manager");
    auto declared = declared_tables();
    declare_tables(cmd.compute, _manager->_tables, declared._declarations);
    return declared;
}

declared_tables bound_resources::declare_raster_access(sg::command_list& cmd) const
{
    CC_ASSERT(_manager != nullptr, "a moved-from bound_resources names no manager");
    auto declared = declared_tables();
    declare_tables(cmd.raster, _manager->_tables, declared._declarations);
    return declared;
}

cc::span<u32 const> bound_resources::elements(bindless_table table) const
{
    CC_ASSERT(_manager != nullptr, "a moved-from bound_resources names no manager");
    CC_ASSERT(table < bindless_table::count_, "not a bindless table");
    return _manager->_tables[u32(table)].acquired;
}

gpu_resource_manager::gpu_resource_manager(sg::context& ctx,
                                           mesh_manager meshes,
                                           quadric_manager quadrics,
                                           texture_manager textures,
                                           attribute_manager attributes,
                                           material_shader_cache shaders,
                                           sg::staging_binding_group_handle group,
                                           cc::vector<table_entry> tables,
                                           texture_policy texture_policy,
                                           work_budget work_budget)
  : meshes(cc::move(meshes)),
    quadrics(cc::move(quadrics)),
    textures(cc::move(textures)),
    attributes(cc::move(attributes)),
    shaders(cc::move(shaders)),
    _group(cc::move(group)),
    _tables(cc::move(tables)),
    _texture_policy(texture_policy),
    _work_budget(work_budget),
    _ctx(&ctx)
{
}

gpu_resource_manager gpu_resource_manager::create(sg::context& ctx, gpu_resource_manager_config const& cfg)
{
    auto tables = cc::vector<table_entry>();

    // A device without binding arrays has no tables: the bound raster mode reads the pools through bound buffers instead.
    if (!ctx.supports(sg::feature::binding_arrays))
        return gpu_resource_manager(
            ctx, mesh_manager::create(ctx, cfg.meshes), quadric_manager::create(ctx, cfg.quadrics),
            texture_manager::create(ctx, cfg.textures), attribute_manager::create(ctx, cfg.attributes),
            material_shader_cache::create(&ctx), nullptr, cc::move(tables), cfg.textures_policy, cfg.work);

    // The tracer's own layout, so the group a trace binds fits its pipeline and sg resolves its footprint by name.
    // It carries the material sampler palette too, as static samplers nothing sets.
    auto group = ctx.persistent.create_staging_binding_group(
        ctx.cached.acquire_binding_group_layout<shaders::tracer::bindless>());

    // One array per binding, owned here: an array cannot refuse an acquire on behalf of its siblings, so nothing
    // else may hold one over a binding of this group.
    tables.reserve(isize(bindless_table::count_));
    for (auto i = u32(0); i < u32(bindless_table::count_); ++i)
    {
        // for_binding clears the array, which is also what tells the group this binding was set — so the
        // "every binding set before the first snapshot" rule is satisfied by wiring alone.
        auto const table = bindless_table(i);
        auto array = sg::bindless_array::for_binding(ctx, group, name_of(table));
        auto recorded_in = cc::vector<u64>::create_defaulted(isize(array.capacity()));
        tables.push_back({.table = table, .array = cc::move(array), .recorded_in = cc::move(recorded_in)});
    }

    return gpu_resource_manager(ctx, mesh_manager::create(ctx, cfg.meshes), quadric_manager::create(ctx, cfg.quadrics),
                                texture_manager::create(ctx, cfg.textures),
                                attribute_manager::create(ctx, cfg.attributes), material_shader_cache::create(&ctx),
                                cc::move(group), cc::move(tables), cfg.textures_policy, cfg.work);
}

void gpu_resource_manager::advance_to(sg::epoch e)
{
    CC_ASSERT(!_locked, "cannot advance the epoch while frozen — the snapshot's indices would not survive it");
    CC_ASSERT(e >= _epoch, "cannot advance to an epoch already left behind — a stale caller would evict this frame's "
                           "working set and walk the epoch backwards");
    if (e == _epoch)
        return;

    meshes.begin_frame(e);
    quadrics.begin_frame(e);
    textures.begin_frame(e);
    attributes.begin_frame(e);
    drawings.begin_frame(e);
    for (auto& t : _tables)
        t.acquired.clear();
    _frame_meshes.clear(); // their transient buffers died with the epoch left
    ++_record_stamp;
    _epoch = e;
}


namespace
{
/// sv::attribute_desc: buffer, offset, stride — three uints, which is what a descriptor slot is sized for.
constexpr i32 attribute_desc_size = 12;

/// Appends `value` to `out` as raw bytes, which is how every slot of a parameter block is written.
template <class T>
void append_pod(cc::vector<byte>& out, T const& value)
{
    auto const src = cc::span<T const>(&value, 1).as_bytes();
    for (auto b : src)
        out.push_back(b);
}
} // namespace

u32 gpu_resource_manager::_slot_index(instance_slot const& slot)
{
    if (slot.kind == material_slot_kind::attribute_descriptor)
    {
        CC_ASSERT(attributes.get(slot.attribute).state == residency::complete,
                  "a block naming an attribute is built only once the attribute is in the pool");
        return u32(acquire_buffer(attributes.pool().as_readonly_buffer()));
    }

    CC_ASSERT(slot.kind == material_slot_kind::texture_index, "only a descriptor or a texture slot names an index");
    return u32(acquire_texture(bindless_table::textures_2d, _slot_texture(slot).as_texture_view()));
}

sg::texture_2d const& gpu_resource_manager::_slot_texture(instance_slot const& slot)
{
    auto const& record = textures.get(slot.texture);

    // Substituted at the SLOT rather than by letting the sample lose to a coarser rank.
    // Losing would be no new code, but it flips the permutation when the texture lands — so every affected
    // mesh would recompile and restart its accumulation mid-load, which is the opposite of what a placeholder
    // is for.
    // Pointing the slot elsewhere keeps the permutation stable across the whole load.
    //
    // `failed` substitutes too, and deliberately not with the same texel: its texture was created and never
    // written, so sampling it reads whatever that allocation happened to hold.
    // Magenta, because the two states are not the same news — `pending` is "not yet" and wants the material's
    // own factor, `failed` is "never" and wants to be seen.
    // `base_resident` is left alone: it is sampleable by definition, just at fewer mips than it will have.
    if (record.state == residency::pending)
        return _placeholder_texture(slot.placeholder_texel, record.texture.format());
    if (record.state == residency::failed)
        return _placeholder_texture(k_failed_texel, record.texture.format());
    return record.texture;
}

cc::vector<sg::texture_2d> gpu_resource_manager::instance_textures(instance_id id)
{
    auto out = cc::vector<sg::texture_2d>();
    for (auto const& slot : get_instance(id).slots)
        if (slot.kind == material_slot_kind::texture_index)
            out.push_back(_slot_texture(slot));
    return out;
}

cc::vector<byte> gpu_resource_manager::build_instance_parameters(instance_record const& r)
{
    // Zero-filled rather than uninitialized: a layout may leave alignment padding between slots, and a block whose padding
    // varies run to run would be two different uploads of the same material.
    auto out = cc::vector<byte>::create_filled(r.size_bytes, byte(0));

    auto const write = [&](i32 offset, cc::span<byte const> bytes)
    {
        CC_ASSERT(offset + bytes.size() <= out.size(), "a parameter slot does not fit the block its layout sized");
        for (auto i = isize(0); i < bytes.size(); ++i)
            out[offset + i] = bytes[i];
    };

    for (auto const& slot : r.slots)
    {
        switch (slot.kind)
        {
        case material_slot_kind::constant:
        case material_slot_kind::sample_transform:
            // Both are bytes the resolution already decided; only where they came from differs.
            write(slot.offset, slot.constant);
            break;

        case material_slot_kind::attribute_descriptor:
        {
            // Tightly packed from the attribute's offset in the pool, so the stride is just the element size.
            auto const offset = u32(attributes.get(slot.attribute).offset);
            u32 const desc[attribute_desc_size / sizeof(u32)] = {_slot_index(slot), offset, slot.element_stride};
            write(slot.offset, cc::span<u32 const>(desc).as_bytes());
            break;
        }

        case material_slot_kind::texture_index:
        {
            auto const index = _slot_index(slot);
            write(slot.offset, cc::span<u32 const>(&index, 1).as_bytes());
            break;
        }
        }
    }

    return out;
}

namespace
{
/// The parameter pool's first size, and the alignment of every block in it: a `load4` reads 16 bytes, and a block on a
/// 16-byte boundary keeps every slot the layout aligned within it aligned in the pool too.
constexpr isize initial_param_pool_bytes = 64 * 1024;
constexpr isize param_block_alignment = 16;

/// Read as `bytes` by every shader, written by uploads, and read back by whoever checks it.
constexpr auto param_pool_usage
    = sg::buffer_usage::readonly_buffer | sg::buffer_usage::copy_dst | sg::buffer_usage::copy_src;
} // namespace

isize gpu_resource_manager::_allocate_parameters(isize bytes)
{
    auto const size = cc::align_up(cc::max(bytes, isize(4)), param_block_alignment);
    if (_param_pool.raw() == nullptr)
    {
        _param_pool = _ctx->persistent.create_buffer<byte>(initial_param_pool_bytes, param_pool_usage);
        _param_ranges.grow(initial_param_pool_bytes);
    }
    auto offset = _param_ranges.allocate(size);
    if (!offset.has_value())
    {
        // Every block uploads again into the larger pool: see `_param_pool`.
        auto const capacity = cc::max(2 * _param_ranges.capacity(), _param_ranges.capacity() + size);
        _param_pool = _ctx->persistent.create_buffer<byte>(capacity, param_pool_usage);
        _param_ranges.grow(capacity);
        ++_param_pool_generation;
        offset = _param_ranges.allocate(size);
        CC_LOG_INFO("grew the parameter pool to {} bytes", capacity);
    }
    CC_ASSERT(offset.has_value(), "a grown pool always fits the range it grew for");
    return offset.value();
}

void gpu_resource_manager::_upload_parameters(sg::command_list& cmd, instance_record& r)
{
    if (r.built_in == _record_stamp)
        return;
    r.built_in = _record_stamp;

    if (r.param_offset < 0)
        r.param_offset = _allocate_parameters(r.size_bytes);

    // Once a block is uploaded, only its indices can move from one epoch to the next: its constants are the record's own.
    // So a later epoch re-acquires each index, as the access declaration needs, and patches only those that moved.
    // A pool replaced since the last upload holds nothing of the block, so it uploads whole.
    if (!r.uploaded.empty())
    {
        auto moved = r.param_generation != _param_pool_generation;
        for (auto const& slot : r.slots)
        {
            if (slot.kind != material_slot_kind::attribute_descriptor && slot.kind != material_slot_kind::texture_index)
                continue;
            auto const index = _slot_index(slot);
            CC_ASSERT(slot.offset + 4 <= r.uploaded.size(), "an index slot does not fit the block its layout sized");
            auto stored = u32(0);
            cc::memcpy(&stored, r.uploaded.data() + slot.offset, 4);
            if (stored == index)
                continue;
            cc::memcpy(r.uploaded.data() + slot.offset, &index, 4);
            moved = true;
        }
        if (moved)
            cmd.upload.data_to_buffer(_param_pool, cc::span<byte const>(r.uploaded), r.param_offset);
        r.param_generation = _param_pool_generation;
        return;
    }

    // An empty block, a material whose every attribute needs no parameter, still names its range, and uploads nothing.
    auto bytes = build_instance_parameters(r);
    if (!bytes.empty())
    {
        cmd.upload.data_to_buffer(_param_pool, cc::span<byte const>(bytes), r.param_offset);
        r.uploaded = cc::move(bytes);
    }
    r.param_generation = _param_pool_generation;
}

shaders::tracer::instance_record gpu_resource_manager::describe_instance(sg::command_list& cmd,
                                                                         quadric_set_id set,
                                                                         instance_id instance)
{
    auto const& q = quadrics.get(set);

    CC_ASSERT(contains_instance(instance), "no such instance_id");
    auto& r = _instances[isize(u32(instance))];

    // A pending batch is traced as the placeholder CUBE through the triangle fallback, so its record has to name the
    // cube's range of the pools — exactly as the mesh overload below does, and for the same reason: the triangle closest hit reads the hit
    // triangle's three corners back out of `inst.vertices` to recompute the geometric normal.
    // The batch's own primitive buffer would be wrong there twice over, since it holds nothing yet AND is not positions.
    //
    // Naming the real buffer while it streams would also stall: a command list that touches a resource a stream is
    // still filling waits for the whole transfer to land, and the first frames would pay that for bytes the placeholder
    // never reads.
    // The cube is uploaded directly rather than streamed, so it is never the thing being waited on.
    // A batch whose attributes still stream is the cube too, as the resolve draws it: its parameter block would bind them.
    auto const pending = q.state != residency::complete || !attributes_resident(instance);
    auto const pool = meshes.vertex_pool().raw()->as_raw_readonly();
    auto const& cube = meshes.placeholder_geometry();

    // The cube shades through the fallback, which reads no parameter block, so none is built: building it binds the attributes.
    // The index pool fills the slot, since a record has to name some buffer there.
    auto param_buffer = u32(acquire_buffer(meshes.index_pool().raw()->as_raw_readonly()));
    auto param_offset = u32(0);
    if (!pending)
    {
        _upload_parameters(cmd, r);
        param_buffer = u32(acquire_buffer(_param_pool.as_readonly_buffer()));
        param_offset = u32(r.param_offset);
    }

    // A landed batch's records and boxes are both blocks of the vertex pool: `base_vertex` is where its records start
    // and `first_index` where its boxes do, in the pool's 12-byte elements.
    // It indexes nothing, so the second field names the boxes, which the raster paths draw each primitive as.
    auto const indices = pending ? meshes.index_pool().raw()->as_raw_readonly() : pool;
    return {.param_buffer = param_buffer,
            .param_offset = param_offset,
            .vertices = u32(acquire_buffer(pool)),
            .indices = u32(acquire_buffer(indices)),
            .base_vertex = pending ? u32(cube.base_vertex) : u32(q.primitives.offset),
            .first_index = pending ? u32(cube.first_index) : u32(q.aabbs.offset),
            .link_mask = ~0u,
            .shade_group = 0,
            .emitter = 0xffffffffu, // lights nothing until a trace's light table names it
            .previous_base_vertex = pending ? u32(cube.base_vertex) : u32(q.primitives.offset)};
}

shaders::tracer::instance_record gpu_resource_manager::describe_instance(sg::command_list& cmd,
                                                                         mesh_id mesh,
                                                                         instance_id instance)
{
    auto const& m = meshes.get(mesh);

    CC_ASSERT(contains_instance(instance), "no such instance_id");
    auto& r = _instances[isize(u32(instance))];

    // A pending mesh is traced as the placeholder cube, so its record has to name the CUBE's range: a hit reads
    // positions back out of the instance to recompute the geometric normal, and the mesh's own range holds nothing yet.
    auto const pending = m.state != residency::complete;
    auto const& geometry = pending ? meshes.placeholder_geometry() : m.geometry;
    auto const vertices = u32(acquire_buffer(meshes.vertex_pool().raw()->as_raw_readonly()));
    auto const indices = u32(acquire_buffer(meshes.index_pool().raw()->as_raw_readonly()));

    // Shaded through the fallback, which reads no parameter block, so the block is neither built nor bound — building it
    // is what would bind a still-streaming attribute buffer.
    // The index pool fills the slot, since a record has to name some buffer there.
    if (pending || !attributes_resident(instance))
        return {.param_buffer = indices,
                .param_offset = 0,
                .vertices = vertices,
                .indices = indices,
                .base_vertex = u32(geometry.base_vertex),
                .first_index = u32(geometry.first_index),
                .link_mask = ~0u,
                .shade_group = 0,
                .emitter = 0xffffffffu, // lights nothing until a trace's light table names it
                .previous_base_vertex = u32(geometry.base_vertex)};

    _upload_parameters(cmd, r);

    // Every index here is this epoch's, minted right where it is written — which is what puts all of them into the access
    // declaration `freeze()` hands the trace.
    return {.param_buffer = u32(acquire_buffer(_param_pool.as_readonly_buffer())),
            .param_offset = u32(r.param_offset),
            .vertices = vertices,
            .indices = indices,
            .base_vertex = u32(geometry.base_vertex),
            .first_index = u32(geometry.first_index),
            .link_mask = ~0u,
            .shade_group = 0,
            .emitter = 0xffffffffu, // lights nothing until a trace's light table names it
            .previous_base_vertex = u32(geometry.base_vertex)};
}

shaders::tracer::instance_record gpu_resource_manager::describe_instance(sg::command_list& cmd,
                                                                         frame_mesh const& mesh,
                                                                         instance_id instance)
{
    CC_ASSERT(contains_instance(instance), "no such instance_id");
    auto& r = _instances[isize(u32(instance))];

    // The mesh's own buffers, from their first element: a frame mesh is a range of nothing but itself.
    auto const vertices = u32(acquire_buffer(mesh.vertices.raw()->as_raw_readonly()));
    auto const indices = u32(acquire_buffer(mesh.indices.raw()->as_raw_readonly()));

    // Attributes still streaming shade the real geometry through the fallback, which reads no parameter block, as describe_instance does for a resident mesh.
    // The index buffer fills the slot, since a record has to name some buffer there.
    if (!attributes_resident(instance))
        return {.param_buffer = indices,
                .param_offset = 0,
                .vertices = vertices,
                .indices = indices,
                .base_vertex = 0,
                .first_index = 0,
                .link_mask = ~0u,
                .shade_group = 0,
                .emitter = 0xffffffffu,
                .previous_base_vertex = mesh.previous_base_vertex};

    _upload_parameters(cmd, r);
    return {.param_buffer = u32(acquire_buffer(_param_pool.as_readonly_buffer())),
            .param_offset = u32(r.param_offset),
            .vertices = vertices,
            .indices = indices,
            .base_vertex = 0,
            .first_index = 0,
            .link_mask = ~0u,
            .shade_group = 0,
            .emitter = 0xffffffffu,
            .previous_base_vertex = mesh.previous_base_vertex};
}

bool gpu_resource_manager::attributes_resident(instance_id instance)
{
    CC_ASSERT(contains_instance(instance), "no such instance_id");
    auto& r = _instances[isize(u32(instance))];
    if (r.resident_in == _record_stamp)
        return true;
    for (auto const& slot : r.slots)
        if (slot.kind == material_slot_kind::attribute_descriptor
            && attributes.get(slot.attribute).state != residency::complete)
            return false;
    r.resident_in = _record_stamp;
    return true;
}

bool gpu_resource_manager::_is_live(sv::resident_mesh const& m)
{
    if (meshes.get_ptr(m.geometry) == nullptr)
        return false;

    for (auto const& a : m.attributes)
    {
        // A per_instance attribute uploads nothing, so it names no record that could go away.
        if (a.attribute == attribute_id::invalid)
            continue;
        if (attributes.get_ptr(a.attribute) == nullptr)
            return false;
    }

    for (auto const& t : m.textures)
        if (textures.get_ptr(t.source.texture) == nullptr)
            return false;

    return true;
}

bool gpu_resource_manager::_is_live(sv::resident_quadric_set const& set)
{
    if (quadrics.get_ptr(set.geometry) == nullptr)
        return false;

    for (auto const& a : set.attributes)
    {
        if (a.attribute == attribute_id::invalid)
            continue; // a per_instance attribute uploads nothing, so it names no record that could go away
        if (attributes.get_ptr(a.attribute) == nullptr)
            return false;
    }

    return true;
}

bool gpu_resource_manager::_is_resident(sv::resident_quadric_set const& set)
{
    auto const* const geometry = quadrics.get_ptr(set.geometry);
    if (geometry == nullptr || geometry->state != residency::complete)
        return false;

    for (auto const& a : set.attributes)
    {
        if (a.attribute == attribute_id::invalid)
            continue;
        auto const* const record = attributes.get_ptr(a.attribute);
        if (record == nullptr || record->state != residency::complete)
            return false;
    }

    return true;
}

bool gpu_resource_manager::_is_resident(sv::resident_mesh const& m)
{
    auto const* const geometry = meshes.get_ptr(m.geometry);
    if (geometry == nullptr || geometry->state != residency::complete)
        return false;

    for (auto const& a : m.attributes)
    {
        // A per_instance attribute uploads nothing, so there is nothing to wait for.
        if (a.attribute == attribute_id::invalid)
            continue;
        auto const* const record = attributes.get_ptr(a.attribute);
        if (record == nullptr || record->state != residency::complete)
            return false;
    }

    for (auto const& t : m.textures)
    {
        auto const* const record = textures.get_ptr(t.source.texture);
        if (record == nullptr || record->state == residency::pending)
            return false;
    }

    return true;
}

/// The content key a GPU slot is cached under, over everything the placement COPIES out of the value.
///
/// A slot names ids that were minted from particular bytes, and every field those came from is public and mutable on
/// `sv::mesh` and reachable through `add` / `clear` on `sv::quadric_set`.
/// So the slot has to be keyed on the content rather than only checked for liveness, or a refilled or reassigned value
/// keeps drawing what it held when it was first placed.
///
/// An attribute contributes its name, format and frequency as well as its hash: `mesh_attribute::hash` covers the
/// element bytes alone, and the binding copies the other three across.
[[nodiscard]] cc::hash128 attributes_digest(cc::span<mesh_attribute const> attributes)
{
    auto& b = cc::byte_stream_builder::thread_local_scratch();
    b.add_pod(i64(attributes.size()));
    for (auto const& a : attributes)
    {
        b.add_string(a.name);
        b.add_pod(a.format);
        b.add_pod(a.frequency);
        b.add_pod(a.hash);
    }
    return cc::hash128::create(b.written_bytes(), impl::attribute_hash_seed);
}

sv::resident_mesh const& gpu_resource_manager::create_mesh(sv::mesh const& data)
{
    CC_ASSERT(!data.geometry.is_empty(), "a mesh needs geometry to be placed in a scene");

    // Placed against this manager before, and every id it named still resolves: the ids are already minted, so all
    // that is left is to say whether they have arrived since.
    // The transform, material and flags are re-read anyway, because those are the parts a caller changes between
    // frames without changing a single payload.
    //
    // `_is_live` is what makes the slot a cache rather than a promise.
    // An id whose record was evicted — the byte budget, or the idle timeout — is dead, and a later acquire of the same
    // content mints a NEW one, so trusting the slot unconditionally would hand the renderer an id nothing resolves and
    // never re-upload the bytes the mesh is still holding.
    // Falling through re-acquires from those bytes, which is the "an eviction is a re-upload" property the design
    // rests on.
    // What the placement copies out of `data`, so a value that changed since it was placed re-acquires.
    // The geometry, the attributes and every field of a texture sample the binding carries across.
    auto const content = [&]
    {
        auto& b = cc::byte_stream_builder::thread_local_scratch();
        b.add_pod(data.geometry.hash);
        b.add_pod(i64(data.textures.size()));
        for (auto const& t : data.textures)
        {
            b.add_string(t.name);
            b.add_pod(t.source.texture.hash);
            b.add_string(t.source.uv_attribute);
            impl::add_sampler(b, t.source.sampler);
            b.add_pod(t.source.swizzle);
            b.add_pod(t.source.transform);
        }
        auto const shape = cc::hash128::create(b.written_bytes(), impl::position_hash_seed);
        return impl::combine_digests(shape, attributes_digest(data.attributes));
    }();

    if (data.cache.manager == _owner && data.cache.content == content && _is_live(data.cache.resources))
    {
        data.cache.resources.transform = data.transform;
        data.cache.resources.material = data.material;
        data.cache.resources.flags = data.flags;
        data.cache.ready = _is_resident(data.cache.resources);
        return data.cache.resources;
    }

    // The box travels with the payload rather than being recomputed from it: the manager keeps it after the bytes are
    // gone, and a placeholder drawn while the geometry is still arriving has nothing else to be sized by.
    auto const box = data.bounds.has_value() ? data.bounds : bounds_of(data.geometry);

    // Both bridges keep the geometry's own content key, so this resolves to a resident id rather than an upload
    // whenever the mesh has not changed.
    auto const geometry = [&]
    {
        if (data.geometry.is_indexed())
        {
            auto payload = indexed_triangle_data::from(data.geometry);
            payload.bounds = box;
            return meshes.acquire(payload);
        }
        auto payload = triangle_data::from(data.geometry);
        payload.bounds = box;
        return meshes.acquire(payload);
    }();

    auto bindings = cc::vector<mesh_attribute_binding>();
    bindings.reserve(data.attributes.size());
    for (auto const& a : data.attributes)
    {
        // A per_instance attribute is one value for the whole mesh, read out of the parameter block rather than off a buffer,
        // so it never becomes a resource and its bytes travel along instead.
        auto const uploads = a.frequency != attribute_frequency::per_instance;
        bindings.push_back(mesh_attribute_binding::of(a, uploads ? attributes.acquire(a) : attribute_id::invalid));
    }

    auto bound_textures = cc::vector<mesh_texture_binding>();
    bound_textures.reserve(data.textures.size());
    for (auto const& t : data.textures)
        bound_textures.push_back({.name = t.name,
                                  .source = {.texture = textures.acquire(t.source.texture),
                                             .uv_attribute = t.source.uv_attribute,
                                             .sampler = t.source.sampler,
                                             .swizzle = t.source.swizzle,
                                             .transform = t.source.transform}});

    data.cache = {.manager = _owner,
                  .resources = {.name = data.name,
                                .geometry = geometry,
                                .attributes = cc::move(bindings),
                                .transform = data.transform,
                                .material = data.material,
                                .flags = data.flags,
                                .textures = cc::move(bound_textures),
                                .bounds = box,
                                .triangle_count = data.geometry.triangle_count(),
                                .vertex_count = data.geometry.vertex_count()},
                  .content = content,
                  .item = {}};

    data.cache.ready = _is_resident(data.cache.resources);
    return data.cache.resources;
}

scene_item gpu_resource_manager::acquire_scene_item(sv::resident_mesh const& mesh)
{
    CC_ASSERT(mesh.geometry != mesh_id::invalid, "a mesh needs geometry to be placed in a scene");

    auto const lib = acquire_material_library();
    CC_ASSERT(lib.has_value(), "shaped-viewer: no material library to resolve a mesh's material through");

    auto const material = mesh.material == material_id::invalid ? default_material(*lib.value()) : mesh.material;
    auto const resolved = resolve_material(*lib.value(), material, mesh);
    auto const& permutation = shaders.acquire(resolved);

    return {.mesh = mesh.geometry,
            .instance = acquire_instance(resolved, permutation.layout),
            .shader_key = permutation.key,
            .transform = mesh.transform};
}

scene_item gpu_resource_manager::acquire_scene_item(sv::mesh const& mesh)
{
    auto const& resident = create_mesh(mesh);

    // `create_mesh` mints the slot anew when an id it names or the content behind one changes, which drops the item with it.
    // It re-reads the material in place, so the material is the one key checked here.
    auto& slot = mesh.cache;
    if (slot.item.has_value() && slot.item_material == resident.material)
    {
        auto item = slot.item.value();
        item.transform = resident.transform;
        return item;
    }

    auto const item = acquire_scene_item(resident);
    slot.item = item;
    slot.item_material = resident.material;
    return item;
}

scene_item gpu_resource_manager::acquire_frame_scene_item(sv::mesh const& mesh)
{
    CC_ASSERT(!mesh.geometry.is_empty(), "a mesh needs geometry to be placed in a scene");

    // Resolution reads the attributes and textures, never the geometry, so a resident_mesh without geometry is what it is resolved against.
    // The attributes are written inline by the command list that draws the mesh, not streamed, so it is never shaded by the fallback for them.
    auto bindings = cc::vector<mesh_attribute_binding>();
    bindings.reserve(mesh.attributes.size());
    for (auto const& a : mesh.attributes)
    {
        auto const uploads = a.frequency != attribute_frequency::per_instance;
        bindings.push_back(mesh_attribute_binding::of(a, uploads ? attributes.acquire_inline(a) : attribute_id::invalid));
    }
    auto bound_textures = cc::vector<mesh_texture_binding>();
    bound_textures.reserve(mesh.textures.size());
    for (auto const& t : mesh.textures)
        bound_textures.push_back({.name = t.name,
                                  .source = {.texture = textures.acquire(t.source.texture),
                                             .uv_attribute = t.source.uv_attribute,
                                             .sampler = t.source.sampler,
                                             .swizzle = t.source.swizzle,
                                             .transform = t.source.transform}});
    auto const resident = sv::resident_mesh{.name = mesh.name,
                                            .attributes = cc::move(bindings),
                                            .transform = mesh.transform,
                                            .material = mesh.material,
                                            .flags = mesh.flags,
                                            .textures = cc::move(bound_textures),
                                            .triangle_count = mesh.geometry.triangle_count(),
                                            .vertex_count = mesh.geometry.vertex_count()};

    auto const lib = acquire_material_library();
    CC_ASSERT(lib.has_value(), "shaped-viewer: no material library to resolve a mesh's material through");
    auto const material = mesh.material == material_id::invalid ? default_material(*lib.value()) : mesh.material;
    auto const resolved = resolve_material(*lib.value(), material, resident);
    auto const& permutation = shaders.acquire(resolved);

    return {.instance = acquire_instance(resolved, permutation.layout),
            .shader_key = permutation.key,
            .lifetime = mesh_lifetime::frame,
            .frame_geometry = mesh.geometry,
            .transform = mesh.transform};
}

sv::frame_mesh const& gpu_resource_manager::acquire_frame_mesh(sg::command_list& cmd,
                                                               triangle_geometry const& geometry,
                                                               bool build_blas)
{
    auto const moves = !geometry.previous_positions.empty();
    auto const key = moves ? impl::combine_digests(geometry.hash, geometry.previous_hash) : geometry.hash;
    auto* found = _frame_meshes.get_ptr(key);
    if (found == nullptr)
    {
        // Build input only where the context builds acceleration structures, which a raster-only device refuses;
        // readonly so a hit, or a raster vertex stage, reads the geometry back.
        auto const builds = _ctx->supports(sg::feature::ray_query) || _ctx->supports(sg::feature::raytracing_pipeline);
        auto usage = sg::buffer_usages(sg::buffer_usage::readonly_buffer);
        if (builds)
            usage = usage | sg::buffer_usage::accel_structure_build_input;

        // Every shader reads a triangle's corners through its indices, so a raw triangle list gets 0, 1, 2, … of its own.
        auto sequential = cc::vector<u32>();
        if (!geometry.is_indexed())
            for (auto i = isize(0); i < geometry.positions.size(); ++i)
                sequential.push_back(u32(i));
        auto const index_span = geometry.is_indexed() ? geometry.indices.span() : cc::span<u32 const>(sequential);
        // The previous positions stand behind the current ones in one buffer, so a record names both by one element.
        auto both = cc::vector<tg::pos3f>();
        if (moves)
        {
            both.reserve(2 * geometry.positions.size());
            both.push_back_range(geometry.positions.span());
            both.push_back_range(geometry.previous_positions.span());
        }
        auto const vertex_span = moves ? cc::span<tg::pos3f const>(both) : geometry.positions.span();
        auto m = frame_mesh{.hash = key,
                            .vertices = _ctx->transient.create_buffer_from_data(cmd, vertex_span, usage),
                            .vertex_count = geometry.vertex_count(),
                            .previous_base_vertex = moves ? u32(geometry.vertex_count()) : 0u,
                            .indices = _ctx->transient.create_buffer_from_data(cmd, index_span, usage),
                            .draw_indices = _ctx->transient.create_buffer_from_data(
                                cmd, index_span, sg::buffer_usages(sg::buffer_usage::index_buffer)),
                            .triangle_count = geometry.triangle_count()};
        found = &_frame_meshes.entry(key).get_or_emplace(cc::move(m));
    }

    if (build_blas && found->blas == nullptr)
        found->blas = cmd.raytracing.build_blas({{.vertices = found->vertices.raw(),
                                                  .vertex_count = found->vertex_count,
                                                  .indices = found->indices.raw(),
                                                  .index_count = found->indices.element_count()}});
    return *found;
}

scene_item gpu_resource_manager::acquire_scene_item(sv::resident_quadric_set const& set)
{
    CC_ASSERT(set.geometry != quadric_set_id::invalid, "a quadric batch needs geometry to be placed in a scene");

    auto const lib = acquire_material_library();
    CC_ASSERT(lib.has_value(), "shaped-viewer: no material library to resolve a quadric batch's material through");

    auto const material = set.material == material_id::invalid ? default_material(*lib.value()) : set.material;

    // Resolved against the BATCH, which is what makes the quadric frequencies reachable and the texture ranks not.
    auto const resolved = resolve_material(*lib.value(), material, set);

    // And generated against the quadric runtime, so the permutation carries an intersection shader.
    auto const& permutation = shaders.acquire_quadric(resolved);

    return {.kind = scene_item_kind::quadric_set,
            .quadrics = set.geometry,
            .instance = acquire_instance(resolved, permutation.layout),
            .shader_key = permutation.key,
            .transform = set.transform};
}

scene_item gpu_resource_manager::acquire_scene_item(sv::quadric_set const& set)
{
    return acquire_scene_item(create_quadric_set(set));
}

sv::resident_quadric_set const& gpu_resource_manager::create_quadric_set(sv::quadric_set const& data)
{
    CC_ASSERT(!data.is_empty(), "a quadric batch needs at least one primitive to be placed in a scene");

    // Placed against this manager before, and every id it named still resolves — see `create_mesh` for why the slot is
    // verified rather than believed.
    // The transform and the material are re-read anyway, since those are what a caller changes between frames without
    // changing a payload.
    // What the placement copies out of `data`: the primitives, and the attributes bound alongside them.
    // `clear()` plus a refill is the documented per-frame pattern, and it changes both without touching the slot.
    auto const content = impl::combine_digests(data.hash(), attributes_digest(data.attributes));

    if (data.cache.manager == _owner && data.cache.content == content && _is_live(data.cache.resources))
    {
        data.cache.resources.transform = data.transform;
        data.cache.resources.material = data.material;
        data.cache.ready = _is_resident(data.cache.resources);
        return data.cache.resources;
    }

    auto const geometry = quadrics.acquire(quadric_data::of(data), meshes);

    auto bindings = cc::vector<mesh_attribute_binding>();
    bindings.reserve(data.attributes.size());
    for (auto const& a : data.attributes)
    {
        auto const uploads = a.frequency != attribute_frequency::per_instance;
        bindings.push_back(mesh_attribute_binding::of(a, uploads ? attributes.acquire(a) : attribute_id::invalid));
    }

    data.cache = {.manager = _owner,
                  .resources = {.name = data.name,
                                .geometry = geometry,
                                .attributes = cc::move(bindings),
                                .transform = data.transform,
                                .material = data.material,
                                .bounds = data.bounds(),
                                .primitive_count = data.primitive_count()},
                  .content = content};

    data.cache.ready = _is_resident(data.cache.resources);
    return data.cache.resources;
}

bool gpu_resource_manager::contains_instance(instance_id id) const
{
    return id != instance_id::invalid && isize(u32(id)) < _instances.size();
}

instance_record const& gpu_resource_manager::get_instance(instance_id id) const
{
    CC_ASSERT(contains_instance(id), "no such instance_id");
    return _instances[isize(u32(id))];
}

instance_id gpu_resource_manager::acquire_instance(resolved_material const& r, material_parameter_layout const& layout)
{
    // The layout is what the generated shader reads, so a block built from a different one would be read at the wrong offsets.
    CC_ASSERT(r.type != nullptr, "a resolved material names its type");

    if (auto const* const resident = _instances_by_key.get_ptr(r.parameter_key); resident != nullptr)
        return *resident;

    auto record = instance_record{.size_bytes = layout.size_bytes};
    record.slots.reserve(layout.slots.size());

    for (auto const& slot : layout.slots)
    {
        auto const& a = r.attributes[slot.attribute_index];
        switch (slot.kind)
        {
        case material_slot_kind::constant:
            CC_ASSERT(a.constant.size() == slot.size_bytes, "a constant slot is its declaration's size");
            record.slots.push_back({.kind = slot.kind,
                                    .offset = slot.offset,
                                    .size_bytes = slot.size_bytes,
                                    .constant = cc::vector<byte>::create_copy_of(a.constant)});
            break;

        case material_slot_kind::attribute_descriptor:
        {
            // A descriptor slot serves either the attribute itself or, for a sampled one, the uv set it samples through.
            auto const* const source = a.sample != nullptr ? a.uv : a.attribute;
            CC_ASSERT(source != nullptr, "a descriptor slot names a mesh attribute the resolve found");
            CC_ASSERT(source->attribute != attribute_id::invalid, "a descriptor slot names an uploaded attribute");
            CC_ASSERT(slot.size_bytes == attribute_desc_size, "an sv::attribute_desc slot is exactly its three uints");
            record.slots.push_back({.kind = slot.kind,
                                    .offset = slot.offset,
                                    .size_bytes = slot.size_bytes,
                                    .attribute = source->attribute,
                                    .element_stride = u32(source->format.size_bytes())});
            break;
        }

        case material_slot_kind::sample_transform:
        {
            CC_ASSERT(a.sample != nullptr, "a sample transform slot names a sampled attribute");
            CC_ASSERT(slot.size_bytes == i32(sizeof(tg::vec4f)) * 2, "a sample transform is a scale and a bias");
            auto bytes = cc::vector<byte>();
            append_pod(bytes, a.sample->transform.scale);
            append_pod(bytes, a.sample->transform.bias);
            record.slots.push_back(
                {.kind = slot.kind, .offset = slot.offset, .size_bytes = slot.size_bytes, .constant = cc::move(bytes)});
            break;
        }

        case material_slot_kind::texture_index:
            CC_ASSERT(a.sample != nullptr, "a texture slot names a sampled attribute");
            CC_ASSERT(slot.size_bytes == i32(sizeof(u32)), "a texture slot is exactly one bindless index");
            // The id is one the caller acquired; whether its PIXELS have arrived is what the block decides per epoch.
            record.slots.push_back({.kind = slot.kind,
                                    .offset = slot.offset,
                                    .size_bytes = slot.size_bytes,
                                    .texture = a.sample->texture,
                                    .placeholder_texel = placeholder_texel_for(a)});
            break;
        }
    }

    auto const id = instance_id(u32(_instances.size()));
    _instances.push_back(cc::move(record));
    _instances_by_key[r.parameter_key] = id;
    return id;
}

sg::bindless_index gpu_resource_manager::acquire_texture(bindless_table table, sg::raw_view const& view)
{
    CC_ASSERT(table != bindless_table::buffers, "acquire_texture is for the texture tables — use acquire_buffer");
    return _acquire(table, view);
}

sg::bindless_index gpu_resource_manager::acquire_buffer(sg::raw_view const& view)
{
    return _acquire(bindless_table::buffers, view);
}

sg::bindless_element_handle gpu_resource_manager::pin_texture(bindless_table table, sg::raw_view const& view)
{
    CC_ASSERT(table != bindless_table::buffers, "pin_texture is for the texture tables — use pin_buffer");
    return _pin(table, view);
}

sg::bindless_element_handle gpu_resource_manager::pin_buffer(sg::raw_view const& view)
{
    return _pin(bindless_table::buffers, view);
}

sg::bindless_index gpu_resource_manager::_acquire(bindless_table table, sg::raw_view const& view)
{
    CC_ASSERT(!_locked, "no acquires while frozen — the bound snapshot could not contain the mint");
    CC_ASSERT(table < bindless_table::count_, "not a bindless table");
    // Without tables the index names nothing, and only a reader binding the resource itself ever runs.
    if (!has_bindless_tables())
        return sg::bindless_index(0);
    auto& t = _tables[u32(table)];
    auto const index = t.array.transient.acquire(view);
    _record(t, u32(index));
    return index;
}

sg::bindless_element_handle gpu_resource_manager::_pin(bindless_table table, sg::raw_view const& view)
{
    CC_ASSERT(table < bindless_table::count_, "not a bindless table");
    CC_ASSERT(has_bindless_tables(), "a pin names an element of a table, which a device without binding arrays has "
                                     "none of");
    auto& t = _tables[u32(table)];
    auto handle = t.array.persistent.acquire(view);

    // A pinned element is resident for as long as the handle lives, so it belongs in every access declaration
    // this epoch — a dispatch reading it through a material buffer never went through acquire.
    _record(t, handle->index());
    return handle;
}

void gpu_resource_manager::_record(table_entry& t, u32 index)
{
    CC_ASSERT(isize(index) < t.recorded_in.size(), "a bindless index outside its array's capacity");

    // Re-acquiring a view returns the index it already has, so the list is deduplicated rather than appended to
    // blindly — an access declaration naming one element twice is not what a dispatch expects.
    // The stamp is what makes that a compare: `acquired` grows across the epoch, so scanning it would cost the
    // n-th acquire n comparisons, on a path both `_acquire` and `_pin` reach.
    if (t.recorded_in[isize(index)] == _record_stamp)
        return;
    t.recorded_in[isize(index)] = _record_stamp;
    t.acquired.push_back(index);
}

texture_id gpu_resource_manager::acquire_texture(texture_data const& texture)
{
    CC_ASSERT(!_locked, "no acquires while frozen — the bound snapshot could not contain the mint");
    auto const id = textures.acquire(texture);

    // Nothing is queued here any more: a freshly acquired texture is `pending`, so whether it will need its chain
    // filled is not knowable until its pixels land.
    // `_queue_mip_work` is what decides that, from the ids `collect_settled` reports.
    return id;
}

sg::texture_2d const& gpu_resource_manager::_placeholder_texture(tg::vec4f texel, sg::pixel_format format)
{
    // The write below is four bytes, one 8-bit channel each, in rgba order.
    // Every format the importer produces is that shape, and a caller reaching `acquire_texture` with another one gets
    // an assert rather than a subresource filled with the wrong number of bytes — which neither the upload scope nor
    // the backend checks.
    // Encoding per format is the real fix and is deferred: TEMPORARY(debt-sv-placeholder-texture-format).
    CC_ASSERT(sg::format_block_extent(format) == 1 && sg::format_block_size(format) == 4,
              "a 1x1 placeholder is written as four 8-bit channels");

    // An sRGB view decodes what it reads, so the value has to be stored encoded to come back as itself.
    // The curve covers the color channels ONLY: alpha in an sRGB format is stored and sampled linearly, so encoding it
    // would hand the shader a number nothing ever decodes — a base-color map bound as `opacity` through `.a` is
    // exactly that case.
    auto const encode = [&](float v, int component)
    {
        auto const clamped = v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);

        auto const stored
            = sg::is_srgb_format(format) && component < 3
                ? (clamped <= 0.0031308f ? clamped * 12.92f : 1.055f * tg::pow(clamped, 1.0f / 2.4f) - 0.055f)
                : clamped;
        return u32(stored * 255.0f + 0.5f);
    };

    auto const rgba
        = encode(texel[0], 0) | (encode(texel[1], 1) << 8) | (encode(texel[2], 2) << 16) | (encode(texel[3], 3) << 24);
    auto const key = u64(rgba) | (u64(u32(format)) << 32);

    if (auto const* const resident = _placeholder_textures.get_ptr(key); resident != nullptr)
        return *resident;

    auto gpu = _ctx->persistent.create_texture_2d({.format = format,
                                                   .width = 1,
                                                   .height = 1,
                                                   .mip_levels = 1,
                                                   .usage = sg::texture_usage::texture | sg::texture_usage::copy_dst});

    // Four bytes, and needed by the very next recording: `ctx.upload`'s automatic wait is exactly right here, which is
    // the same reasoning that puts the bulk traffic on `ctx.stream` instead.
    byte const pixels[4]
        = {byte(rgba & 0xFFu), byte((rgba >> 8) & 0xFFu), byte((rgba >> 16) & 0xFFu), byte((rgba >> 24) & 0xFFu)};
    auto cmd = _ctx->create_command_list();
    cmd->upload.bytes_to_texture(gpu.raw(), pixels, {});
    _ctx->submit_command_list(cc::move(cmd));

    _placeholder_textures[key] = cc::move(gpu);
    return _placeholder_textures[key];
}

void gpu_resource_manager::_collect_textures()
{
    auto landed = cc::vector<texture_id>();
    (void)textures.collect_settled(landed);
    _queue_mip_work(landed);
}

void gpu_resource_manager::_queue_mip_work(cc::span<texture_id const> landed)
{
    for (auto const id : landed)
    {
        auto const* const record = textures.get_ptr(id);
        if (record == nullptr || _is_pending(id))
            continue;

        // A texture that arrived with its whole chain has nothing left but the encode.
        if (record->state == residency::complete)
        {
            _queue_compression(id);
            continue;
        }
        if (!_texture_policy.generate_mips || record->state != residency::base_resident)
            continue;

        // Queued rather than done here: generating a full chain inline is exactly the stall the budget spreads out.
        // Both routines count a level the same way, and a texture that reached neither path allocated no level
        // beyond what it was given — so this is zero for it and it is never queued.
        auto const dispatches = sr::box_filter_mipmap_routine::level_count(record->texture, record->uploaded_mips);
        if (dispatches > 0)
            _pending.push_back({.texture = id, .kind = work_kind::mips, .dispatches = dispatches});
    }
}

namespace
{
/// What an RGBA8 texture is compressed to: BC7, which keeps every channel, since one texture may be bound through
/// any swizzle of its four and the sampling code is the same whatever it holds.
sg::pixel_format compressed_format_of(sg::pixel_format source)
{
    return sr::bc_compress_routine::target_for(source, sg::pixel_format::bc7_rgba_unorm);
}
} // namespace

void gpu_resource_manager::_queue_compression(texture_id id)
{
    auto const* const record = textures.get_ptr(id);
    if (!_texture_policy.compress || record == nullptr || record->compressed)
        return;

    auto const& t = record->texture;
    if (t.format() != sg::pixel_format::rgba8_unorm && t.format() != sg::pixel_format::rgba8_unorm_srgb)
        return;
    if (!sr::bc_compress_routine::can_compress(*_ctx, t.format(), compressed_format_of(t.format())))
        return;
    if (t.width() < _texture_policy.compress_min_extent || t.height() < _texture_policy.compress_min_extent)
        return;
    // A BC texture whose extent is no multiple of its block needs the device to say so.
    if ((t.width() % 4 != 0 || t.height() % 4 != 0) && !_ctx->supports(sg::feature::unaligned_block_compression))
        return;

    // One encode and one copy per level.
    _pending.push_back({.texture = id, .kind = work_kind::compress, .dispatches = record->total_mips});
}

bool gpu_resource_manager::_compress(sg::command_list& cmd, texture_id id)
{
    auto const* const record = textures.get_ptr(id);
    auto const& source = record->texture;

    // Asked first, so a declined encoder leaves nothing recorded and no texture half filled.
    auto const target = compressed_format_of(source.format());
    if (!sr::bc_compress_routine::try_acquire(
             cmd, sr::bc_compress_routine::target_for(sg::pixel_format::rgba8_unorm, target))
             .is_ready())
        return false;

    auto compressed
        = _ctx->persistent.create_texture_2d({.format = target,
                                              .width = source.width(),
                                              .height = source.height(),
                                              .mip_levels = record->total_mips,
                                              .usage = sg::texture_usage::texture | sg::texture_usage::copy_dst});
    for (auto level = i32(0); level < record->total_mips; ++level)
    {
        auto const outcome = sr::bc_compress_routine::execute(cmd, source, compressed, level);
        CC_ASSERT(outcome == sg::routine_outcome::executed, "a ready encoder executes every level it is given");
    }
    // The element the uploaded texture was sampled through would otherwise hold it resident until the table fills,
    // and the swap would cost memory rather than save it.
    // A device without binding arrays has no table, and nothing holds the uploaded texture but the record.
    auto const replaced = sg::raw_view(source.as_texture_view());
    textures.replace_with_compressed(id, cc::move(compressed));
    if (has_bindless_tables())
        _tables[u32(bindless_table::textures_2d)].array.transient.release(replaced);
    return true;
}

void gpu_resource_manager::wait_for_pending_uploads()
{
    attributes.wait_for_settled();
    meshes.wait_for_settled();
    quadrics.wait_for_settled(meshes);

    auto landed = cc::vector<texture_id>();
    textures.wait_for_settled(landed);
    _queue_mip_work(landed);
}

i32 gpu_resource_manager::record_pending_work(sg::command_list& cmd)
{
    // Whatever landed since the last epoch is finished first, so a mesh whose geometry arrived draws its real
    // triangles this frame rather than next.
    // What ORDER the transfers themselves ran in is the streaming actor's business, decided by the priority each
    // acquire set — this only collects the results.
    (void)attributes.collect_settled(&cmd);
    (void)meshes.collect_settled();
    (void)quadrics.collect_settled(meshes);
    _collect_textures();

    if (_work_budget.max_dispatches_per_epoch <= 0 || _pending.empty())
        return 0;

    auto spent = i32(0);
    auto keep = cc::vector<pending_work>();
    auto keep_compression = cc::vector<texture_id>();
    for (auto const& w : _pending)
    {
        auto const* const record = textures.get_ptr(w.texture);
        if (record == nullptr)
            continue; // evicted since it was queued, so nobody is waiting on it any more

        // Oldest first, and a request that does not fit is not split: a partially generated chain would read
        // as complete while its tail is still uninitialized.
        if (spent + w.dispatches > _work_budget.max_dispatches_per_epoch && spent > 0)
        {
            keep.push_back(w);
            continue;
        }

        if (w.kind == work_kind::compress)
        {
            // Still compiling: kept, as a declined mip pass is, since nothing else would ever ask again.
            if (!_compress(cmd, w.texture))
            {
                keep.push_back(w);
                continue;
            }
            spent += w.dispatches;
            continue;
        }

        // `texture_manager::acquire` decided already, from the format and the device, and gave this texture the usage
        // the matching routine needs, so the usage is the answer.
        auto const outcome
            = record->texture.raw()->usage().has(sg::texture_usage::image)
                ? sr::box_filter_mipmap_routine::execute(cmd, record->texture, record->uploaded_mips)
                : sr::raster_box_filter_mipmap_routine::execute(cmd, record->texture, record->uploaded_mips);
        if (outcome == sg::routine_outcome::declined)
        {
            // The routine is still compiling, so nothing was recorded.
            // The request stays pending rather than being marked done: marking it would leave the texture without
            // its mips forever, and nothing downstream would ever ask again.
            keep.push_back(w);
            continue;
        }
        spent += w.dispatches;
        textures.mark_mips_complete(w.texture);

        // Its chain is complete now, which is what the encode needs; it waits its turn behind what is already queued.
        keep_compression.push_back(w.texture);
    }
    _pending = cc::move(keep);
    for (auto const id : keep_compression)
        _queue_compression(id);
    return spent;
}

bool gpu_resource_manager::_is_pending(texture_id id) const
{
    for (auto const& w : _pending)
        if (w.texture == id)
            return true;
    return false;
}

void gpu_resource_manager::lock()
{
    CC_ASSERT(!_locked, "already locked");
    _locked = true;
}

void gpu_resource_manager::unlock()
{
    CC_ASSERT(_locked, "unlock without a lock");
    _locked = false;
}

bound_resources gpu_resource_manager::freeze()
{
    lock();
    if (!has_bindless_tables())
        return bound_resources(*this, nullptr);
    return bound_resources(*this, _group->snapshot());
}

cc::result<bound_resources> gpu_resource_manager::try_freeze()
{
    lock();
    if (!has_bindless_tables())
        return bound_resources(*this, nullptr);
    auto group = _group->try_snapshot();
    if (group.has_error())
        unlock();
    CC_RETURN_IF_ERROR(group);
    return bound_resources(*this, cc::move(group.value()));
}

sg::binding_group_layout_handle const& gpu_resource_manager::bindless_layout() const
{
    CC_ASSERT(has_bindless_tables(), "a device without binding arrays has no bindless layout");
    return _group->layout();
}

u32 gpu_resource_manager::table_capacity(bindless_table table) const
{
    return _array_of(table)->capacity();
}

sg::bindless_array* gpu_resource_manager::_array_of(bindless_table table)
{
    CC_ASSERT(table < bindless_table::count_, "not a bindless table");
    return &_tables[u32(table)].array;
}

sg::bindless_array const* gpu_resource_manager::_array_of(bindless_table table) const
{
    CC_ASSERT(table < bindless_table::count_, "not a bindless table");
    return &_tables[u32(table)].array;
}
} // namespace sv

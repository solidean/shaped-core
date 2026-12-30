// metal_raytracing: ray-tracing acceleration-structure builds (cmd.raytracing).
// Translates the backend-neutral geometry / instance inputs to MTL4 descriptors, sizes the result from the device, and
// records the build on the compute encoder — which is where MTL4 puts acceleration-structure work, alongside dispatch
// and the copies that stand in for a blit encoder.
// See libs/graphics/shaped-graphics/docs/concepts/acceleration-structures.md.

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/function/function_ref.hh>
#include <shaped-graphics/backends/metal/metal_acceleration_structure.hh>
#include <shaped-graphics/backends/metal/metal_command_list.hh>
#include <shaped-graphics/backends/metal/metal_context.hh>
#include <shaped-graphics/backends/metal/metal_memory_heap.hh>
#include <shaped-graphics/raytracing/blas_table.hh>

namespace sg::backend::metal
{
namespace
{
[[nodiscard]] MTL::AccelerationStructureUsage to_metal_usage(sg::accel_build_flags f)
{
    CC_ASSERT(!f.has_all(sg::accel_build_flag::fast_trace | sg::accel_build_flag::fast_build),
              "fast_trace and fast_build are mutually exclusive");

    auto out = MTL::AccelerationStructureUsage(MTL::AccelerationStructureUsageNone);
    if (f.has(sg::accel_build_flag::fast_trace))
        out = MTL::AccelerationStructureUsage(out | MTL::AccelerationStructureUsagePreferFastIntersection);
    if (f.has(sg::accel_build_flag::fast_build))
        out = MTL::AccelerationStructureUsage(out | MTL::AccelerationStructureUsagePreferFastBuild);
    if (f.has(sg::accel_build_flag::allow_update))
        out = MTL::AccelerationStructureUsage(out | MTL::AccelerationStructureUsageRefit);
    if (f.has(sg::accel_build_flag::minimize_memory))
        out = MTL::AccelerationStructureUsage(out | MTL::AccelerationStructureUsageMinimizeMemory);

    // accel_build_flag::allow_compaction has no counterpart and needs none: Metal's
    // copyAndCompactAccelerationStructure works on any built structure, where DXR and Vulkan want the opt-in at build.
    // Accepted and ignored, which is Metal asking for less ceremony rather than offering less capability.
    return out;
}

/// Downcast and validate a build-input buffer, asserting the contract the sg scope forwards without checking.
[[nodiscard]] metal_buffer const& require_build_input(sg::raw_buffer_handle const& buffer, char const* what)
{
    CC_ASSERT(buffer != nullptr, "acceleration-structure build input buffer is null");
    CC_ASSERT(!buffer->is_expired(), "build input buffer is a transient buffer used past its epoch (expired)");
    CC_ASSERT(buffer->usage().has(sg::buffer_usage::accel_structure_build_input),
              "acceleration-structure build input buffer must have buffer_usage::accel_structure_build_input");
    (void)what;
    return static_cast<metal_buffer const&>(*buffer);
}

[[nodiscard]] MTL4::BufferRange range_of(metal_buffer const& buffer, isize offset_in_bytes, isize length_in_bytes)
{
    CC_ASSERT(offset_in_bytes >= 0 && length_in_bytes >= 0, "a build input range must not be negative");
    CC_ASSERT(offset_in_bytes + length_in_bytes <= buffer.size_in_bytes(), "a build input range is out of bounds");
    return MTL4::BufferRange::Make(buffer.gpu_address() + u64(offset_in_bytes), u64(length_in_bytes));
}

/// Where a moving geometry's keyframe ranges are read from, given them, adding what holds them to the build's inputs.
using motion_table_fn
    = cc::function_ref<MTL4::BufferRange(cc::span<MTL4::BufferRange const> table, cc::vector<sg::raw_buffer_handle>& inputs)>;

/// The MTL4 descriptor of a triangle BLAS of `geometries`, which the build and the size query share, retained for the caller to release,
/// and the buffers its build reads into `inputs`.
/// Only a build fills a moving geometry's keyframe table, which `motion_table` places; the sizes read its length alone.
[[nodiscard]] MTL4::PrimitiveAccelerationStructureDescriptor* describe_triangles(
    cc::span<sg::blas_triangles const> geometries,
    sg::accel_build_flags flags,
    int hit_record_stride,
    motion_table_fn motion_table,
    cc::vector<sg::raw_buffer_handle>& inputs)
{
    cc::vector<MTL4::AccelerationStructureGeometryDescriptor*> geometry_descs;

    // A BLAS whose vertices move is a motion structure, every geometry of it with a pose per keyframe over [0, 1]: a
    // geometry that stands still repeats its one pose.
    auto keyframes = isize(1);
    for (auto const& g : geometries)
        keyframes = cc::max(keyframes, 1 + g.later_poses.size());
    for (auto const& g : geometries)
        CC_ASSERT(g.later_poses.empty() || 1 + g.later_poses.size() == keyframes, "the moving geometries of one BLAS "
                                                                                  "take as many poses each");

    for (auto const& g : geometries)
    {
        CC_ASSERT(g.vertex_count > 0, "triangle geometry needs a positive vertex_count");
        auto const& vertices = require_build_input(g.vertices, "vertices");

        auto const triangle_count = g.indices != nullptr ? g.index_count / 3 : g.vertex_count / 3;
        if (g.indices != nullptr)
            CC_ASSERT(g.index_count % 3 == 0, "an indexed triangle geometry needs index_count % 3 == 0");
        else
            CC_ASSERT(g.vertex_count % 3 == 0, "a non-indexed triangle geometry needs vertex_count % 3 == 0");
        CC_ASSERT(triangle_count > 0, "triangle geometry resolves to zero triangles");

        auto const vertex_bytes = g.vertex_count * g.vertex_stride_in_bytes;
        auto const configure = [&](auto* d)
        {
            d->setVertexStride(NS::UInteger(g.vertex_stride_in_bytes));
            d->setVertexFormat(MTL::AttributeFormatFloat3);
            d->setTriangleCount(NS::UInteger(triangle_count));
            d->setOpaque(g.is_opaque);
        };
        auto* triangles = static_cast<MTL4::AccelerationStructureTriangleGeometryDescriptor*>(nullptr);
        auto* motion = static_cast<MTL4::AccelerationStructureMotionTriangleGeometryDescriptor*>(nullptr);
        auto* d = static_cast<MTL4::AccelerationStructureGeometryDescriptor*>(nullptr);
        if (keyframes == 1)
        {
            triangles = MTL4::AccelerationStructureTriangleGeometryDescriptor::alloc()->init();
            triangles->setVertexBuffer(range_of(vertices, g.vertex_offset_in_bytes, vertex_bytes));
            configure(triangles);
            d = triangles;
        }
        else
        {
            // the keyframes' vertex buffers, as a buffer of one range each, which the build reads by address
            auto table = cc::vector<MTL4::BufferRange>();
            for (auto k = isize(0); k < keyframes; ++k)
            {
                auto const* const pose = k == 0 || g.later_poses.empty() ? nullptr : &g.later_poses[k - 1];
                auto const& buffer = pose != nullptr ? require_build_input(pose->vertices, "later_poses") : vertices;
                table.push_back(
                    range_of(buffer, pose != nullptr ? pose->offset_in_bytes : g.vertex_offset_in_bytes, vertex_bytes));
                if (pose != nullptr)
                    inputs.push_back(pose->vertices);
            }
            motion = MTL4::AccelerationStructureMotionTriangleGeometryDescriptor::alloc()->init();
            motion->setVertexBuffers(motion_table(table, inputs));
            configure(motion);
            d = motion;
        }

        // **DXR's geometry contribution to the hit index, which Metal spells per geometry descriptor.**
        // The instance's own offset alone makes every geometry of a BLAS select one hit group, so a BLAS whose second
        // geometry needs a different any-hit would run the first's.
        // DXR multiplies it per trace; Metal has no per-trace term, so the stride is baked here, and the ray
        // contribution is which of the shader table's per-ray-type intersection tables the kernel traces with.
        d->setIntersectionFunctionTableOffset(NS::UInteger(geometry_descs.size() * isize(hit_record_stride)));

        if (g.indices != nullptr)
        {
            auto const& indices = require_build_input(g.indices, "indices");
            auto const index_width = g.index_type == sg::index_format::uint16 ? isize(2) : isize(4);
            auto const range = range_of(indices, g.index_offset_in_bytes, g.index_count * index_width);
            auto const type = g.index_type == sg::index_format::uint16 ? MTL::IndexTypeUInt16 : MTL::IndexTypeUInt32;
            if (motion != nullptr)
            {
                motion->setIndexBuffer(range);
                motion->setIndexType(type);
            }
            else
            {
                triangles->setIndexBuffer(range);
                triangles->setIndexType(type);
            }
            inputs.push_back(g.indices);
        }

        if (g.transform != nullptr)
        {
            auto const& transform = require_build_input(g.transform, "transform");
            auto const range = range_of(transform, g.transform_offset_in_bytes, 12 * isize(sizeof(float)));
            // sg's transform is row-major 3x4 — the DXR / Vulkan wire layout — and Metal takes it verbatim rather than
            // transposed, which is what MatrixLayout is for.
            if (motion != nullptr)
            {
                motion->setTransformationMatrixBuffer(range);
                motion->setTransformationMatrixLayout(MTL::MatrixLayoutRowMajor);
            }
            else
            {
                triangles->setTransformationMatrixBuffer(range);
                triangles->setTransformationMatrixLayout(MTL::MatrixLayoutRowMajor);
            }
            inputs.push_back(g.transform);
        }

        inputs.push_back(g.vertices);
        geometry_descs.push_back(d);
    }

    auto* const array = NS::Array::array(reinterpret_cast<NS::Object* const*>(geometry_descs.data()),
                                         NS::UInteger(geometry_descs.size()));

    auto* const descriptor = MTL4::PrimitiveAccelerationStructureDescriptor::alloc()->init();
    descriptor->setGeometryDescriptors(array);
    descriptor->setUsage(to_metal_usage(flags));
    if (keyframes > 1)
    {
        descriptor->setMotionKeyframeCount(NS::UInteger(keyframes));
        descriptor->setMotionStartTime(0.0f);
        descriptor->setMotionEndTime(1.0f);
    }
    // the descriptor holds the array, which holds them
    for (auto* const d : geometry_descs)
        d->release();
    return descriptor;
}

/// The MTL4 descriptor of a procedural BLAS of `geometries`, as describe_triangles gives a triangle one.
[[nodiscard]] MTL4::PrimitiveAccelerationStructureDescriptor* describe_aabbs(cc::span<sg::blas_aabbs const> geometries,
                                                                             sg::accel_build_flags flags,
                                                                             int hit_record_stride,
                                                                             cc::vector<sg::raw_buffer_handle>& inputs)
{
    cc::vector<MTL4::AccelerationStructureBoundingBoxGeometryDescriptor*> geometry_descs;

    for (auto const& g : geometries)
    {
        CC_ASSERT(g.aabb_count > 0, "procedural geometry needs a positive aabb_count");
        CC_ASSERT(g.aabb_stride_in_bytes % 8 == 0, "aabb_stride_in_bytes must be a multiple of 8");
        auto const& aabbs = require_build_input(g.aabbs, "aabbs");

        auto* const d = MTL4::AccelerationStructureBoundingBoxGeometryDescriptor::alloc()->init();
        d->setBoundingBoxBuffer(range_of(aabbs, g.aabb_offset_in_bytes, g.aabb_count * g.aabb_stride_in_bytes));
        d->setBoundingBoxStride(NS::UInteger(g.aabb_stride_in_bytes));
        d->setBoundingBoxCount(NS::UInteger(g.aabb_count));
        d->setOpaque(g.is_opaque);
        d->setIntersectionFunctionTableOffset(
            NS::UInteger(geometry_descs.size() * isize(hit_record_stride))); // see the triangle path

        inputs.push_back(g.aabbs);
        geometry_descs.push_back(d);
    }

    auto* const array = NS::Array::array(reinterpret_cast<NS::Object* const*>(geometry_descs.data()),
                                         NS::UInteger(geometry_descs.size()));

    auto* const descriptor = MTL4::PrimitiveAccelerationStructureDescriptor::alloc()->init();
    descriptor->setGeometryDescriptors(array);
    descriptor->setUsage(to_metal_usage(flags));
    for (auto* const d : geometry_descs)
        d->release();
    return descriptor;
}

[[nodiscard]] sg::blas_build_sizes sizes_of(MTL::AccelerationStructureSizes const& sizes)
{
    return {.storage_in_bytes = isize(sizes.accelerationStructureSize),
            .build_scratch_in_bytes = isize(sizes.buildScratchBufferSize),
            .update_scratch_in_bytes = isize(sizes.refitScratchBufferSize)};
}

/// An empty structure of `size_in_bytes`, its own or placed at `storage`, resident from here on.
[[nodiscard]] MTL::AccelerationStructure* create_accel(metal_context& ctx,
                                                       isize size_in_bytes,
                                                       sg::allocation_info const& storage)
{
    auto* const device = ctx.device();

    // A placed structure is one of its placement heap's own, which is how Metal suballocates one: a structure is no buffer here.
    auto* accel = static_cast<MTL::AccelerationStructure*>(nullptr);
    if (storage.is_placed())
    {
        auto const placed = device->heapAccelerationStructureSizeAndAlign(NS::UInteger(size_in_bytes));
        CC_ASSERT(storage.size_in_bytes >= isize(placed.size), "the storage placed for an acceleration structure holds "
                                                               "less than the heap's requirements for its size");
        auto const& heap = static_cast<metal_memory_heap const&>(*storage.heap);
        accel = heap.heap()->newAccelerationStructure(NS::UInteger(size_in_bytes), NS::UInteger(storage.offset));
        CC_ASSERT(accel != nullptr, "the metal heap refused a placed acceleration structure — check the offset's "
                                    "alignment and room");
    }
    else
    {
        accel = device->newAccelerationStructure(NS::UInteger(size_in_bytes));
        CC_ASSERT(accel != nullptr, "the metal device refused an acceleration structure");
    }

    // Residency is declared rather than inferred: MTL4 removed useResource, and a structure outside every residency
    // set the queue knows about is simply not there when the build runs — with no validation message to say so.
    ctx.residency().add(accel);
    return accel;
}
} // namespace

bool metal_command_list::raytracing_is_supported() const
{
    return _metal_context.supports(sg::feature::ray_query) || _metal_context.supports(sg::feature::raytracing_pipeline);
}

MTL::AccelerationStructure* metal_command_list::build_accel_common(MTL4::AccelerationStructureDescriptor* descriptor,
                                                                   isize& out_size,
                                                                   isize& out_build_scratch,
                                                                   isize& out_update_scratch,
                                                                   allocation_info const& storage)
{
    auto* const device = _metal_context.device();

    // One query answers all three sizes, refit scratch included — which is the number update_scratch_size_in_bytes
    // holds a slot for, long before anything refits.
    auto const sizes = device->accelerationStructureSizes(descriptor);
    CC_ASSERT(sizes.accelerationStructureSize > 0, "metal reported a zero-size acceleration structure");

    out_size = isize(sizes.accelerationStructureSize);
    out_build_scratch = isize(sizes.buildScratchBufferSize);
    out_update_scratch = isize(sizes.refitScratchBufferSize);

    return create_accel(_metal_context, out_size, storage);
}

sg::blas_handle metal_command_list::build_blas_common(MTL4::PrimitiveAccelerationStructureDescriptor* descriptor,
                                                      cc::span<sg::raw_buffer_handle const> input_buffers,
                                                      sg::accel_build_flags flags,
                                                      int geometry_count,
                                                      allocation_info const& storage)
{
    CC_ASSERT(raytracing_is_supported(), "ray tracing is not supported on this device (check "
                                         "cmd.raytracing.is_supported())");

    auto size = isize(0);
    auto build_scratch = isize(0);
    auto update_scratch = isize(0);
    auto* const accel = build_accel_common(descriptor, size, build_scratch, update_scratch, storage);

    auto const result = std::make_shared<metal_blas>(_metal_context, accel, size, build_scratch, update_scratch, flags,
                                                     geometry_count, descriptor->motionKeyframeCount() > 1, storage.heap);

    auto const scratch_raw
        = _metal_context.transient.create_raw_buffer(build_scratch, sg::buffer_usage::readwrite_buffer);

    // Only the structure itself is an acceleration structure (accel_write).
    // Scratch is a plain read-write buffer and the geometry inputs are ordinary reads, so a prior upload of them
    // becomes the copy-to-read barrier through the same tracker every other resource uses.
    declare_accel(result, result->storage(), sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    declare_buffer(scratch_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    for (auto const& in : input_buffers)
        declare_buffer(in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    flush_barriers();

    auto const& scratch = static_cast<metal_buffer const&>(*scratch_raw);
    compute_encoder()->buildAccelerationStructure(accel, descriptor, range_of(scratch, 0, build_scratch));

    return result;
}

sg::blas_handle metal_command_list::raytracing_build_blas_triangles(cc::span<blas_triangles const> geometries,
                                                                    accel_build_flags flags,
                                                                    int hit_record_stride,
                                                                    allocation_info const& storage)
{
    CC_ASSERT(!geometries.empty(), "build_blas needs at least one geometry");
    auto const scope = autorelease_scope();

    cc::vector<sg::raw_buffer_handle> inputs;
    // the keyframes' vertex buffers, as a buffer of one range each, which the build reads by address
    auto const upload_table = [&](cc::span<MTL4::BufferRange const> table, cc::vector<sg::raw_buffer_handle>& in)
    {
        auto const table_bytes = isize(table.size() * sizeof(MTL4::BufferRange));
        auto const table_raw = _metal_context.transient.create_raw_buffer(
            table_bytes, sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
        upload_bytes_to_buffer(table_raw, cc::as_bytes(table), 0);
        in.push_back(table_raw);
        return range_of(static_cast<metal_buffer const&>(*table_raw), 0, table_bytes);
    };
    auto* const descriptor = describe_triangles(geometries, flags, hit_record_stride, upload_table, inputs);
    auto const result = build_blas_common(descriptor, inputs, flags, int(geometries.size()), storage);
    descriptor->release();
    return result;
}

sg::micromap_handle metal_command_list::raytracing_build_micromap(micromap_triangles const& /*triangles*/,
                                                                  allocation_info const& /*storage*/)
{
    CC_UNREACHABLE("metal has no opacity micromaps, and reports no sg::feature::opacity_micromap");
}

sg::blas_handle metal_command_list::raytracing_build_blas_aabbs(cc::span<blas_aabbs const> geometries,
                                                                accel_build_flags flags,
                                                                int hit_record_stride,
                                                                allocation_info const& storage)
{
    CC_ASSERT(!geometries.empty(), "build_blas needs at least one geometry");
    auto const scope = autorelease_scope();

    cc::vector<sg::raw_buffer_handle> inputs;
    auto* const descriptor = describe_aabbs(geometries, flags, hit_record_stride, inputs);
    auto const result = build_blas_common(descriptor, inputs, flags, int(geometries.size()), storage);
    descriptor->release();
    return result;
}

void metal_command_list::refit_blas_common(sg::blas const& target,
                                           MTL4::PrimitiveAccelerationStructureDescriptor* descriptor,
                                           cc::span<sg::raw_buffer_handle const> input_buffers)
{
    CC_ASSERT(dynamic_cast<metal_blas const*>(&target) != nullptr, "refit_blas: the BLAS is not a metal blas");
    auto const& blas = static_cast<metal_blas const&>(target);
    auto const scratch_raw = _metal_context.transient.create_raw_buffer(
        cc::max(target.update_scratch_size_in_bytes(), isize(1)), sg::buffer_usage::readwrite_buffer);

    // The refit reads and writes the structure, so it is ordered after every trace and build that read it before.
    declare_accel(target.shared_from_this(), blas.storage(), sg::pipeline_stage_flag::accel_build,
                  sg::access_flag::accel_read | sg::access_flag::accel_write);
    declare_buffer(scratch_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    for (auto const& in : input_buffers)
        declare_buffer(in, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    flush_barriers();

    // In place: the structure is the refit's source and its destination.
    auto const& scratch = static_cast<metal_buffer const&>(*scratch_raw);
    auto* const accel = blas.storage().accel();
    compute_encoder()->refitAccelerationStructure(accel, descriptor, accel,
                                                  range_of(scratch, 0, target.update_scratch_size_in_bytes()));
}

void metal_command_list::raytracing_refit_blas_triangles(sg::blas const& target, cc::span<blas_triangles const> geometries)
{
    auto const scope = autorelease_scope();
    cc::vector<sg::raw_buffer_handle> inputs;
    auto const upload_table = [&](cc::span<MTL4::BufferRange const> table, cc::vector<sg::raw_buffer_handle>& in)
    {
        auto const table_bytes = isize(table.size() * sizeof(MTL4::BufferRange));
        auto const table_raw = _metal_context.transient.create_raw_buffer(
            table_bytes, sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
        upload_bytes_to_buffer(table_raw, cc::as_bytes(table), 0);
        in.push_back(table_raw);
        return range_of(static_cast<metal_buffer const&>(*table_raw), 0, table_bytes);
    };
    // The descriptor must be the build's, its hit-record stride included.
    auto* const descriptor
        = describe_triangles(geometries, target.build_flags(), target.hit_record_stride(), upload_table, inputs);
    refit_blas_common(target, descriptor, inputs);
    descriptor->release();
}

void metal_command_list::raytracing_refit_blas_aabbs(sg::blas const& target, cc::span<blas_aabbs const> geometries)
{
    auto const scope = autorelease_scope();
    cc::vector<sg::raw_buffer_handle> inputs;
    auto* const descriptor = describe_aabbs(geometries, target.build_flags(), target.hit_record_stride(), inputs);
    refit_blas_common(target, descriptor, inputs);
    descriptor->release();
}

sg::raw_buffer_handle metal_command_list::raytracing_write_compacted_sizes(cc::span<sg::blas_handle const> built)
{
    auto const scope = autorelease_scope();

    auto const sizes_raw = _metal_context.transient.create_raw_buffer(
        built.size() * isize(sizeof(u64)), sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_src);

    // the encoder reads the structures the builds just wrote, so all of it is ordered after them, by one barrier
    for (auto const& b : built)
    {
        CC_ASSERT(dynamic_cast<metal_blas const*>(b.get()) != nullptr, "the BLAS is not a metal blas");
        declare_accel(b, static_cast<metal_blas const&>(*b).storage(), sg::pipeline_stage_flag::accel_build,
                      sg::access_flag::accel_read);
    }
    declare_buffer(sizes_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    flush_barriers();

    auto const& sizes = static_cast<metal_buffer const&>(*sizes_raw);
    for (auto i = isize(0); i < built.size(); ++i)
        compute_encoder()->writeCompactedAccelerationStructureSize(
            static_cast<metal_blas const&>(*built[i]).storage().accel(),
            range_of(sizes, i * isize(sizeof(u64)), isize(sizeof(u64))));
    return sizes_raw;
}

sg::blas_handle metal_command_list::raytracing_compact_blas(sg::blas const& source,
                                                            isize size_in_bytes,
                                                            allocation_info const& storage)
{
    CC_ASSERT(dynamic_cast<metal_blas const*>(&source) != nullptr, "compact_blas: the BLAS is not a metal blas");
    auto const scope = autorelease_scope();
    auto const& from = static_cast<metal_blas const&>(source);

    auto* const accel = create_accel(_metal_context, size_in_bytes, storage);
    auto const result
        = std::make_shared<metal_blas>(_metal_context, accel, size_in_bytes, source.build_scratch_size_in_bytes(),
                                       source.update_scratch_size_in_bytes(), source.build_flags(),
                                       source.geometry_count(), from.is_moving(), storage.heap);

    declare_accel(source.shared_from_this(), from.storage(), sg::pipeline_stage_flag::accel_build,
                  sg::access_flag::accel_read);
    declare_accel(result, result->storage(), sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    flush_barriers();

    compute_encoder()->copyAndCompactAccelerationStructure(from.storage().accel(), accel);
    return result;
}

sg::blas_build_sizes metal_context::query_blas_build_sizes(cc::span<sg::blas_triangles const> geometries,
                                                           sg::accel_build_flags flags) const
{
    auto const scope = autorelease_scope();
    cc::vector<sg::raw_buffer_handle> inputs;
    // the sizes read a keyframe table's length, never its ranges, so any address of the right length stands for it
    auto const sized_table = [&](cc::span<MTL4::BufferRange const> table, cc::vector<sg::raw_buffer_handle>&)
    { return MTL4::BufferRange::Make(table.front().bufferAddress, u64(table.size() * sizeof(MTL4::BufferRange))); };
    auto* const descriptor = describe_triangles(geometries, flags, 1, sized_table, inputs);
    auto const sizes = _device->accelerationStructureSizes(descriptor);
    descriptor->release();
    CC_ASSERT(sizes.accelerationStructureSize > 0, "metal reported a zero-size acceleration structure");
    return sizes_of(sizes);
}

sg::blas_build_sizes metal_context::query_blas_build_sizes(cc::span<sg::blas_aabbs const> geometries,
                                                           sg::accel_build_flags flags) const
{
    auto const scope = autorelease_scope();
    cc::vector<sg::raw_buffer_handle> inputs;
    auto* const descriptor = describe_aabbs(geometries, flags, 1, inputs);
    auto const sizes = _device->accelerationStructureSizes(descriptor);
    descriptor->release();
    CC_ASSERT(sizes.accelerationStructureSize > 0, "metal reported a zero-size acceleration structure");
    return sizes_of(sizes);
}

sg::tlas_handle metal_command_list::raytracing_build_tlas(cc::span<tlas_instance const> instances,
                                                          accel_build_flags flags,
                                                          lifetime_scope)
{
    CC_ASSERT(raytracing_is_supported(), "ray tracing is not supported on this device (check "
                                         "cmd.raytracing.is_supported())");
    CC_ASSERT(!instances.empty(), "build_tlas needs at least one instance");
    auto const scope = autorelease_scope();

    // **MTL4 requires the descriptor Metal calls "indirect".**
    // `setInstancedAccelerationStructures` — the side array the default and userID descriptors index into — exists
    // only on the Metal 3 descriptor, so an MTL4 build names each BLAS by `accelerationStructureID` instead.
    // Despite the name that is the direct analogue of DXR's by-address reference, and its fields are exactly
    // sg::tlas_instance's.
    cc::vector<MTL::IndirectAccelerationStructureInstanceDescriptor> instance_descs;
    instance_descs.reserve(instances.size());
    cc::vector<sg::blas_handle> referenced_blases;

    for (auto const& inst : instances)
    {
        CC_ASSERT(inst.blas != nullptr, "tlas_instance.blas is null");
        CC_ASSERT(!inst.blas->is_expired(), "tlas_instance.blas is expired");
        CC_ASSERT(inst.instance_id < (1u << 24), "tlas_instance.instance_id must fit in 24 bits");
        CC_ASSERT(inst.hit_group_offset < (1u << 24), "tlas_instance.hit_group_offset must fit in 24 bits");
        auto const& mtl_blas = static_cast<metal_blas const&>(*inst.blas);

        MTL::IndirectAccelerationStructureInstanceDescriptor d = {};
        // sg's transform is row-major 3x4 and PackedFloat4x3 is four packed float3 columns, so the two are transposes.
        // The descriptor's layout is fixed, unlike the geometry transform's, so this one is transposed by hand.
        for (int col = 0; col < 4; ++col)
        {
            d.transformationMatrix.columns[col].x = inst.transform[0 * 4 + col];
            d.transformationMatrix.columns[col].y = inst.transform[1 * 4 + col];
            d.transformationMatrix.columns[col].z = inst.transform[2 * 4 + col];
        }
        d.userID = inst.instance_id;
        d.mask = inst.mask;
        d.intersectionFunctionTableOffset = inst.hit_group_offset;
        d.accelerationStructureID = mtl_blas.storage().resource_id();

        auto options = MTL::AccelerationStructureInstanceOptions(MTL::AccelerationStructureInstanceOptionNone);
        switch (inst.cull_mode)
        {
        case sg::instance_cull_mode::back:
            break; // default winding, no flag
        case sg::instance_cull_mode::front:
            options = MTL::AccelerationStructureInstanceOptions(
                options | MTL::AccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise);
            break;
        case sg::instance_cull_mode::none:
            options = MTL::AccelerationStructureInstanceOptions(
                options | MTL::AccelerationStructureInstanceOptionDisableTriangleCulling);
            break;
        }
        if (inst.opaque_override.has_value())
            options = MTL::AccelerationStructureInstanceOptions(
                options
                | (inst.opaque_override.value() ? MTL::AccelerationStructureInstanceOptionOpaque
                                                : MTL::AccelerationStructureInstanceOptionNonOpaque));
        d.options = options;

        instance_descs.push_back(d);
        referenced_blases.push_back(inst.blas);
    }

    // A TLAS of which an instance moves is a motion structure: every instance takes its transform at time 0 and at
    // time 1 from a buffer of its own, a still one the same twice.
    auto moves = false;
    auto reaches_motion = false;
    for (auto const& inst : instances)
    {
        moves = moves || inst.transform_at_end.has_value();
        reaches_motion = reaches_motion || static_cast<metal_blas const&>(*inst.blas).is_moving();
    }
    reaches_motion = reaches_motion || moves;
    auto motion_descs = cc::vector<MTL::IndirectAccelerationStructureMotionInstanceDescriptor>();
    auto transforms = cc::vector<MTL::PackedFloat4x3>();
    if (moves)
        for (auto i = isize(0); i < instances.size(); ++i)
        {
            auto const& d = instance_descs[i];
            motion_descs.push_back({.options = d.options,
                                    .mask = d.mask,
                                    .intersectionFunctionTableOffset = d.intersectionFunctionTableOffset,
                                    .userID = d.userID,
                                    .accelerationStructureID = d.accelerationStructureID,
                                    .motionTransformsStartIndex = u32(transforms.size()),
                                    .motionTransformsCount = 2,
                                    .motionStartBorderMode = MTL::MotionBorderModeClamp,
                                    .motionEndBorderMode = MTL::MotionBorderModeClamp,
                                    .motionStartTime = 0.0f,
                                    .motionEndTime = 1.0f});
            transforms.push_back(d.transformationMatrix);
            auto at_end = d.transformationMatrix;
            if (auto const& end = instances[i].transform_at_end; end.has_value())
                for (int col = 0; col < 4; ++col)
                {
                    at_end.columns[col].x = end.value()[0 * 4 + col];
                    at_end.columns[col].y = end.value()[1 * 4 + col];
                    at_end.columns[col].z = end.value()[2 * 4 + col];
                }
            transforms.push_back(at_end);
        }

    auto const stride = moves ? isize(sizeof(MTL::IndirectAccelerationStructureMotionInstanceDescriptor))
                              : isize(sizeof(MTL::IndirectAccelerationStructureInstanceDescriptor));
    auto const instance_raw = _metal_context.transient.create_raw_buffer(
        isize(instances.size()) * stride, sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);

    if (moves)
        upload_bytes_to_buffer(
            instance_raw,
            cc::as_bytes(cc::span<MTL::IndirectAccelerationStructureMotionInstanceDescriptor const>(motion_descs)), 0);
    else
        upload_bytes_to_buffer(
            instance_raw,
            cc::as_bytes(cc::span<MTL::IndirectAccelerationStructureInstanceDescriptor const>(instance_descs)), 0);

    auto const& instance_buffer = static_cast<metal_buffer const&>(*instance_raw);

    auto* const descriptor = MTL4::InstanceAccelerationStructureDescriptor::alloc()->init();
    descriptor->setInstanceDescriptorBuffer(range_of(instance_buffer, 0, isize(instances.size()) * stride));
    descriptor->setInstanceDescriptorStride(NS::UInteger(stride));
    descriptor->setInstanceCount(NS::UInteger(instances.size()));
    descriptor->setInstanceDescriptorType(moves ? MTL::AccelerationStructureInstanceDescriptorTypeIndirectMotion
                                                : MTL::AccelerationStructureInstanceDescriptorTypeIndirect);
    descriptor->setInstanceTransformationMatrixLayout(MTL::MatrixLayoutColumnMajor);
    descriptor->setUsage(to_metal_usage(flags));
    auto transforms_raw = sg::raw_buffer_handle();
    if (moves)
    {
        transforms_raw = _metal_context.transient.create_raw_buffer(
            isize(transforms.size() * sizeof(MTL::PackedFloat4x3)),
            sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
        upload_bytes_to_buffer(transforms_raw, cc::as_bytes(cc::span<MTL::PackedFloat4x3 const>(transforms)), 0);
        descriptor->setMotionTransformBuffer(range_of(static_cast<metal_buffer const&>(*transforms_raw), 0,
                                                      isize(transforms.size() * sizeof(MTL::PackedFloat4x3))));
        descriptor->setMotionTransformCount(NS::UInteger(transforms.size()));
    }

    auto size = isize(0);
    auto build_scratch = isize(0);
    auto update_scratch = isize(0);
    auto* const accel = build_accel_common(descriptor, size, build_scratch, update_scratch);

    // what a ray-tracing kernel reads to find a closest hit's record, which the intersection result does not carry
    auto offsets = cc::vector<u32>();
    for (auto const& inst : instances)
        offsets.push_back(inst.hit_group_offset);
    auto const hit_group_offsets = _metal_context.persistent.create_raw_buffer(
        isize(offsets.size() * sizeof(u32)),
        sg::buffer_usage::readonly_buffer | sg::buffer_usage::copy_dst | sg::buffer_usage::copy_src);
    upload_bytes_to_buffer(hit_group_offsets, cc::as_bytes(cc::span<u32 const>(offsets)), 0);

    auto const result = std::make_shared<metal_tlas>(_metal_context, accel, size, build_scratch, update_scratch, flags,
                                                     int(instances.size()), cc::move(referenced_blases),
                                                     hit_group_offsets, reaches_motion);

    auto const scratch_raw
        = _metal_context.transient.create_raw_buffer(build_scratch, sg::buffer_usage::readwrite_buffer);

    // The top-level build writes the structure, uses scratch as a plain read-write buffer, reads the packed instance
    // descriptors as an ordinary buffer, and reads every referenced BLAS *as* an acceleration structure.
    declare_accel(result, result->storage(), sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    declare_buffer(scratch_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    declare_buffer(instance_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    if (transforms_raw != nullptr)
        declare_buffer(transforms_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    for (auto const& inst : instances)
    {
        auto const& mtl_blas = static_cast<metal_blas const&>(*inst.blas);
        declare_accel(inst.blas, mtl_blas.storage(), sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    }
    flush_barriers();

    auto const& scratch = static_cast<metal_buffer const&>(*scratch_raw);
    compute_encoder()->buildAccelerationStructure(accel, descriptor, range_of(scratch, 0, build_scratch));

    descriptor->release();
    return result;
}

u64 metal_context::blas_address_of(sg::blas const& blas) const
{
    return static_cast<metal_blas const&>(blas).storage().resource_id()._impl;
}

// SGL's metal record is Metal's descriptor at SGL's stride, which the platform's `gpu_tlas_instance` is.
static_assert(sizeof(sg::gpu_tlas_instance) >= sizeof(MTL::IndirectAccelerationStructureInstanceDescriptor));
static_assert(sizeof(sg::gpu_tlas_instance) % 4 == 0);

void metal_command_list::gather_hit_group_offsets(gpu_tlas_instances const& written,
                                                  raw_buffer_handle const& offsets,
                                                  isize first)
{
    if (written.count == 0)
        return;
    auto gather = _metal_context.offset_gather().pipeline(_metal_context.device(), _metal_context.compiler());
    if (gather.has_error())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed, gather.error().to_string());
        return;
    }

    auto const stride = u64(sizeof(sg::gpu_tlas_instance));
    auto const in_record
        = u64(offsetof(MTL::IndirectAccelerationStructureInstanceDescriptor, intersectionFunctionTableOffset));
    auto const params = metal_offset_gather_params{
        .source
        = static_cast<metal_buffer const&>(*written.records).gpu_address() + u64(written.offset_in_bytes) + in_record,
        .destination = static_cast<metal_buffer const&>(*offsets).gpu_address() + u64(first) * sizeof(u32),
        .count = u32(written.count),
        .stride = u32(stride),
    };
    auto const staging = _metal_context.upload_ring().reserve(isize(sizeof(params)));
    if (!staging.is_valid())
    {
        _metal_context.report_feedback_error(sg::device_error_kind::creation_failed,
                                             "a tlas's hit-group offsets could not be staged: the metal device refused "
                                             "a one-off staging buffer");
        return;
    }
    adopt_overflow_staging(staging);
    cc::memcpy(staging.bytes().data(), &params, sizeof(params));

    suspend_render_encoder("a tlas build");
    declare_buffer(written.records, sg::pipeline_stage_flag::compute, sg::access_flag::storage_read);
    declare_buffer(offsets, sg::pipeline_stage_flag::compute, sg::access_flag::shader_write);
    flush_barriers();

    // The gather borrows the debug window's slot and the encoder's pipeline, both given back after it.
    auto* const encoder = compute_encoder();
    auto* const table = argument_table();
    table->setAddress(staging.buffer->gpuAddress() + u64(staging.offset), NS::UInteger(k_debug_window_buffer_index));
    encoder->setArgumentTable(table);
    encoder->setComputePipelineState(gather.value());
    encoder->dispatchThreads(MTL::Size(NS::UInteger(written.count), 1, 1), MTL::Size(64, 1, 1));
    if (_bound_debug_window != nullptr)
        table->setAddress(static_cast<metal_buffer const&>(*_bound_debug_window).gpu_address(),
                          NS::UInteger(k_debug_window_buffer_index));
    if (_bound_compute != nullptr)
        encoder->setComputePipelineState(_bound_compute->state());
}

sg::tlas_handle metal_command_list::raytracing_build_written_tlas(cc::span<tlas_instance const> instances,
                                                                  gpu_tlas_instances const& written,
                                                                  accel_build_flags flags,
                                                                  lifetime_scope)
{
    CC_ASSERT(raytracing_is_supported(), "ray tracing is not supported on this device (check "
                                         "cmd.raytracing.is_supported())");
    auto const scope = autorelease_scope();

    // The host's instances are written as the records are, at the records' stride with their transform in rows, so one
    // indirect descriptor reads both: the host's first, then the records copied after them.
    auto const stride = isize(sizeof(sg::gpu_tlas_instance));
    auto const host_count = instances.size();
    auto const count = host_count + isize(written.count);
    auto host_bytes = cc::vector<byte>::create_filled(host_count * stride, byte(0));
    auto offsets = cc::vector<u32>::create_filled(count, u32(0));
    auto referenced_blases = cc::vector<sg::blas_handle>();
    auto reaches_motion = false;
    for (auto i = isize(0); i < host_count; ++i)
    {
        auto const& inst = instances[i];
        CC_ASSERT(inst.blas != nullptr, "tlas_instance.blas is null");
        CC_ASSERT(!inst.blas->is_expired(), "tlas_instance.blas is expired");
        CC_ASSERT(inst.instance_id < (1u << 24), "tlas_instance.instance_id must fit in 24 bits");
        CC_ASSERT(inst.hit_group_offset < (1u << 24), "tlas_instance.hit_group_offset must fit in 24 bits");
        CC_ASSERT(!inst.transform_at_end.has_value(), "metal builds no moving instance beside GPU-written ones");
        auto const& mtl_blas = static_cast<metal_blas const&>(*inst.blas);

        auto d = MTL::IndirectAccelerationStructureInstanceDescriptor{};
        // the descriptor reads its transform as rows here, sg's own layout
        cc::memcpy(&d.transformationMatrix, inst.transform, sizeof(d.transformationMatrix));
        d.userID = inst.instance_id;
        d.mask = inst.mask;
        d.intersectionFunctionTableOffset = inst.hit_group_offset;
        d.accelerationStructureID = mtl_blas.storage().resource_id();
        auto options = u32(MTL::AccelerationStructureInstanceOptionNone);
        if (inst.cull_mode == sg::instance_cull_mode::front)
            options |= u32(MTL::AccelerationStructureInstanceOptionTriangleFrontFacingWindingCounterClockwise);
        else if (inst.cull_mode == sg::instance_cull_mode::none)
            options |= u32(MTL::AccelerationStructureInstanceOptionDisableTriangleCulling);
        if (inst.opaque_override.has_value())
            options |= u32(inst.opaque_override.value() ? MTL::AccelerationStructureInstanceOptionOpaque
                                                        : MTL::AccelerationStructureInstanceOptionNonOpaque);
        d.options = MTL::AccelerationStructureInstanceOptions(options);
        cc::memcpy(host_bytes.data() + i * stride, &d, sizeof(d));

        offsets[i] = inst.hit_group_offset;
        referenced_blases.push_back(inst.blas);
        reaches_motion = reaches_motion || mtl_blas.is_moving();
    }
    // the records may name any BLAS of their tables, each held and read as a host instance's is
    for (auto const& table : written.tables)
        for (auto const& blas : table->blases())
        {
            CC_ASSERT(dynamic_cast<metal_blas const*>(blas.get()) != nullptr, "a table's blas is not a metal blas");
            referenced_blases.push_back(blas);
            reaches_motion = reaches_motion || static_cast<metal_blas const&>(*blas).is_moving();
        }

    auto const instance_raw = _metal_context.transient.create_raw_buffer(
        count * stride, sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    if (host_count > 0)
        upload_bytes_to_buffer(instance_raw, host_bytes, 0);
    copy_buffer_region(written.records, instance_raw, written.offset_in_bytes, host_count * stride,
                       isize(written.count) * stride);
    u32 const counted[] = {u32(count)};
    auto const count_raw = _metal_context.transient.create_raw_buffer(
        isize(sizeof(counted)), sg::buffer_usage::accel_structure_build_input | sg::buffer_usage::copy_dst);
    upload_bytes_to_buffer(count_raw, cc::as_bytes(cc::span<u32 const>(counted)), 0);

    auto const& instance_buffer = static_cast<metal_buffer const&>(*instance_raw);
    auto* const descriptor = MTL4::IndirectInstanceAccelerationStructureDescriptor::alloc()->init();
    descriptor->setInstanceDescriptorBuffer(range_of(instance_buffer, 0, count * stride));
    descriptor->setInstanceDescriptorStride(NS::UInteger(stride));
    descriptor->setMaxInstanceCount(NS::UInteger(count));
    descriptor->setInstanceCountBuffer(range_of(static_cast<metal_buffer const&>(*count_raw), 0, isize(sizeof(counted))));
    descriptor->setInstanceDescriptorType(MTL::AccelerationStructureInstanceDescriptorTypeIndirect);
    // CHK-518's affine3 is three rows of four floats, which a shader wrote and the host's were written as
    descriptor->setInstanceTransformationMatrixLayout(MTL::MatrixLayoutRowMajor);
    descriptor->setUsage(to_metal_usage(flags));

    auto size = isize(0);
    auto build_scratch = isize(0);
    auto update_scratch = isize(0);
    auto* const accel = build_accel_common(descriptor, size, build_scratch, update_scratch);

    // A kernel finds a closest hit's record by its instance's offset, which a record holds where a shader wrote it.
    auto const hit_group_offsets = _metal_context.persistent.create_raw_buffer(
        count * isize(sizeof(u32)),
        sg::buffer_usage::readwrite_buffer | sg::buffer_usage::copy_dst | sg::buffer_usage::copy_src);
    upload_bytes_to_buffer(hit_group_offsets, cc::as_bytes(cc::span<u32 const>(offsets)), 0);
    gather_hit_group_offsets(written, hit_group_offsets, host_count);

    auto const result
        = std::make_shared<metal_tlas>(_metal_context, accel, size, build_scratch, update_scratch, flags, int(count),
                                       cc::move(referenced_blases), hit_group_offsets, reaches_motion);
    auto const scratch_raw
        = _metal_context.transient.create_raw_buffer(build_scratch, sg::buffer_usage::readwrite_buffer);

    declare_accel(result, result->storage(), sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_write);
    declare_buffer(scratch_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_write);
    declare_buffer(instance_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    declare_buffer(count_raw, sg::pipeline_stage_flag::accel_build, sg::access_flag::shader_read);
    for (auto const& inst : instances)
        declare_accel(inst.blas, static_cast<metal_blas const&>(*inst.blas).storage(),
                      sg::pipeline_stage_flag::accel_build, sg::access_flag::accel_read);
    for (auto const& table : written.tables)
        for (auto const& blas : table->blases())
            declare_accel(blas, static_cast<metal_blas const&>(*blas).storage(), sg::pipeline_stage_flag::accel_build,
                          sg::access_flag::accel_read);
    flush_barriers();

    auto const& scratch = static_cast<metal_buffer const&>(*scratch_raw);
    compute_encoder()->buildAccelerationStructure(accel, descriptor, range_of(scratch, 0, build_scratch));

    descriptor->release();
    return result;
}

sg::tlas_handle metal_command_list::raytracing_build_written_transient_tlas(cc::span<tlas_instance_ref const> instances,
                                                                            gpu_tlas_instances const& written,
                                                                            accel_build_flags flags)
{
    // metal keeps no transient structures, so the TLAS holds its BLASes after all
    auto held = cc::vector<tlas_instance>();
    held.reserve(instances.size());
    for (auto const& inst : instances)
        held.push_back(inst.held());
    return raytracing_build_written_tlas(held, written, flags, lifetime_scope::persistent);
}
} // namespace sg::backend::metal

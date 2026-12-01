// dx12 bind-path creation: binding_group_layout / pipeline_layout / compute_pipeline / binding_group.
// The heavy bodies live in the respective dx12_*.cc; these are the context create_dx12_* entry points.
// Plus the sg::context override forwarders, which unpack the description and downcast the abstract layout handles.

#include <clean-core/common/profiling.hh>
#include <clean-core/record/value.hh>
#include <shaped-graphics/backends/dx12/dx12_binding_group.hh>
#include <shaped-graphics/backends/dx12/dx12_binding_group_layout.hh>
#include <shaped-graphics/backends/dx12/dx12_compute_pipeline.hh>
#include <shaped-graphics/backends/dx12/dx12_context.hh>
#include <shaped-graphics/backends/dx12/dx12_pipeline_layout.hh>
#include <shaped-graphics/backends/dx12/dx12_raster_pipeline.hh>
#include <shaped-graphics/backends/dx12/dx12_raytracing_pipeline.hh>
#include <shaped-graphics/backends/dx12/dx12_raytracing_shader_table.hh>
#include <shaped-graphics/backends/dx12/dx12_staging_binding_group.hh>
#include <shaped-graphics/backends/dx12/dx12_view_desc.hh>
#include <shaped-graphics/binding/pipeline_layout.hh>
#include <shaped-graphics/compute/compute_pipeline.hh>
#include <shaped-graphics/raster/raster_pipeline.hh>
#include <shaped-graphics/raytracing/raytracing_pipeline.hh>
#include <shaped-graphics/raytracing/raytracing_shader_table.hh>

namespace
{
/// Names a shader a pipeline create builds, inside its scope, so a recording tells one slow create from the rest.
void record_pipeline_shader(sg::compiled_shader const& shader)
{
    CC_RECORD("sg.pipeline.entry_point", cc::string_view(shader.entry_point));
    CC_RECORD("sg.pipeline.bytecode_bytes", shader.bytecode.size());
}

/// Whether a create was handed a cached blob, and whether the driver took it: the persistent tier's hit, as it landed.
void record_cached_blob_use(bool offered, bool used)
{
    CC_RECORD("sg.pipeline.cached_blob_offered", offered);
    CC_RECORD("sg.pipeline.cached_blob_used", used);
}
} // namespace

namespace sg::backend::dx12
{
namespace
{
// Layouts and pipelines are cached schemas — persistent only; a transient one is a category error.
// (binding_groups, by contrast, support both lifetimes.)
void require_persistent(sg::lifetime_scope scope)
{
    CC_ASSERT(scope == sg::lifetime_scope::persistent, "binding_group_layout / pipeline_layout / compute_pipeline must "
                                                       "be persistent");
}
} // namespace

// --- backend-typed creates -----------------------------------------------------------------------

cc::result<dx12_binding_group_layout_handle> dx12_context::create_dx12_binding_group_layout(
    cc::span<sg::binding const> bindings,
    cc::span<sg::named_sampler const> static_samplers,
    sg::lifetime_scope scope)
{
    require_persistent(scope);
    // a layout that reaches a tlas is the earliest sign of a hardware trace
    for (auto const& b : bindings)
        if (b.type == sg::binding_type::acceleration_structure && !b.traced_in_software)
            warm_up_builder();
    return dx12_binding_group_layout::create(bindings, static_samplers);
}

cc::result<dx12_pipeline_layout_handle> dx12_context::create_dx12_pipeline_layout(sg::pipeline_layout_description const& desc,
                                                                                  sg::lifetime_scope scope)
{
    require_persistent(scope);
    return dx12_pipeline_layout::create(_device.Get(), desc.groups, desc.static_samplers, desc.inline_constants,
                                        desc.dispatch_grid, desc.mesh_polyfill, this);
}

cc::result<dx12_compute_pipeline_handle> dx12_context::create_dx12_compute_pipeline(sg::compiled_shader const& shader,
                                                                                    dx12_pipeline_layout_handle layout,
                                                                                    cc::span<byte const> cached_pipeline,
                                                                                    sg::lifetime_scope scope)
{
    // Pipeline creation is the multi-millisecond one: the driver compiles here, and a cached blob is the difference
    // between a stutter and none.
    CC_RECORD_SCOPE("sg.pipeline.compute.create");
    record_pipeline_shader(shader);

    require_persistent(scope);
    auto pipeline = dx12_compute_pipeline::create(_device.Get(), cc::move(layout), shader, cached_pipeline);
    if (pipeline.has_value())
        record_cached_blob_use(!cached_pipeline.empty(), pipeline.value()->used_cached_pipeline());
    return pipeline;
}

cc::result<dx12_raster_pipeline_handle> dx12_context::create_dx12_raster_pipeline(sg::raster_pipeline_description const& desc,
                                                                                  dx12_pipeline_layout_handle layout,
                                                                                  sg::lifetime_scope scope)
{
    CC_RECORD_SCOPE("sg.pipeline.raster.create");
    record_pipeline_shader(desc.vertex_shader);
    if (desc.fragment_shader.has_value())
        record_pipeline_shader(desc.fragment_shader.value());
    if (desc.mesh_shader.has_value())
        record_pipeline_shader(desc.mesh_shader.value());

    require_persistent(scope);
    // an Intel GPU restores no mesh-shaded blob: docs/bugs-external/intel-d3d12-mesh-pipeline-built-after-a-restore-draws-nothing
    auto const mesh_blobs = metrics.adapter().vendor_id != 0x8086 || metrics.adapter().is_software;
    auto pipeline = dx12_raster_pipeline::create(_device.Get(), cc::move(layout), desc, mesh_blobs);
    if (pipeline.has_value())
        record_cached_blob_use(!desc.cached_pipeline.empty(), pipeline.value()->used_cached_pipeline());
    return pipeline;
}

cc::result<dx12_raytracing_pipeline_handle> dx12_context::create_dx12_raytracing_pipeline(
    sg::raytracing_pipeline_description const& desc,
    dx12_pipeline_layout_handle layout,
    sg::lifetime_scope scope)
{
    CC_RECORD_SCOPE("sg.pipeline.raytracing.create");
    for (auto const& raygen : desc.raygen_shaders)
        record_pipeline_shader(raygen);

    require_persistent(scope);
    warm_up_builder();
    return dx12_raytracing_pipeline::create(_device.Get(), cc::move(layout), desc,
                                            supports(sg::feature::opacity_micromap));
}

cc::result<dx12_raytracing_shader_table_handle> dx12_context::create_dx12_raytracing_shader_table(
    sg::raytracing_shader_table_description const& desc,
    sg::lifetime_scope scope)
{
    CC_RECORD_SCOPE("sg.pipeline.shader_table.create");

    require_persistent(scope);
    return dx12_raytracing_shader_table::create(*this, desc);
}

cc::result<dx12_binding_group_handle> dx12_context::create_dx12_binding_group(dx12_binding_group_layout_handle layout,
                                                                              cc::span<sg::named_view const> views,
                                                                              cc::span<sg::named_sampler const> samplers,
                                                                              sg::lifetime_scope scope)
{
    return dx12_binding_group::create(*this, cc::move(layout), views, samplers, scope);
}

cc::result<dx12_staging_binding_group_handle> dx12_context::create_dx12_staging_binding_group(
    dx12_binding_group_layout_handle layout,
    int unbounded_capacity,
    sg::lifetime_scope scope)
{
    CC_ASSERT(scope == sg::lifetime_scope::persistent, "a staging_binding_group is persistent — it exists to outlive "
                                                       "the epoch that built it");
    return dx12_staging_binding_group::create(*this, cc::move(layout), unbounded_capacity);
}

cc::result<dx12_descriptor_ref> dx12_context::create_dx12_render_target_view(sg::render_target_view const& view)
{
    cpu_descriptor_slot const slot = _rtv_heap->allocate();
    if (slot == cpu_descriptor_slot::invalid)
        return cc::error("render_target_view: RTV descriptor heap exhausted");
    D3D12_CPU_DESCRIPTOR_HANDLE const dst = _rtv_heap->cpu_at(slot);
    create_render_target_view(_device.Get(), view, dst);
    return dx12_descriptor_ref{.handle = dst, .slot = slot};
}

cc::result<dx12_descriptor_ref> dx12_context::create_dx12_depth_stencil_view(sg::depth_stencil_view const& view)
{
    cpu_descriptor_slot const slot = _dsv_heap->allocate();
    if (slot == cpu_descriptor_slot::invalid)
        return cc::error("depth_stencil_view: DSV descriptor heap exhausted");
    D3D12_CPU_DESCRIPTOR_HANDLE const dst = _dsv_heap->cpu_at(slot);
    create_depth_stencil_view(_device.Get(), view, dst);
    return dx12_descriptor_ref{.handle = dst, .slot = slot};
}

// --- sg::context override forwarders --------------------------------------------------------------

cc::result<sg::binding_group_layout_handle> dx12_context::try_create_binding_group_layout(
    cc::span<sg::binding const> bindings,
    cc::span<sg::named_sampler const> static_samplers,
    sg::lifetime_scope scope)
{
    return note_device_loss_on_error(
        cc::result<sg::binding_group_layout_handle>(create_dx12_binding_group_layout(bindings, static_samplers, scope)),
        "create_binding_group_layout");
}

cc::result<sg::pipeline_layout_handle> dx12_context::try_create_pipeline_layout(sg::pipeline_layout_description const& desc,
                                                                                sg::lifetime_scope scope)
{
    return note_device_loss_on_error(cc::result<sg::pipeline_layout_handle>(create_dx12_pipeline_layout(desc, scope)),
                                     "create_pipeline_layout");
}

cc::result<sg::compute_pipeline_handle> dx12_context::try_create_compute_pipeline(sg::compute_pipeline_description const& desc,
                                                                                  sg::lifetime_scope scope)
{
    auto dx = std::dynamic_pointer_cast<dx12_pipeline_layout const>(desc.layout);
    CC_ASSERT(dx != nullptr, "pipeline_layout is not a dx12 pipeline_layout");
    return note_device_loss_on_error(cc::result<sg::compute_pipeline_handle>(create_dx12_compute_pipeline(
                                         desc.shader, cc::move(dx), desc.cached_pipeline.span(), scope)),
                                     "create_compute_pipeline");
}

cc::result<sg::raster_pipeline_handle> dx12_context::try_create_raster_pipeline(sg::raster_pipeline_description const& desc,
                                                                                sg::lifetime_scope scope)
{
    auto dx = std::dynamic_pointer_cast<dx12_pipeline_layout const>(desc.layout);
    CC_ASSERT(dx != nullptr, "pipeline_layout is not a dx12 pipeline_layout");
    return note_device_loss_on_error(
        cc::result<sg::raster_pipeline_handle>(create_dx12_raster_pipeline(desc, cc::move(dx), scope)), "create_raster_"
                                                                                                        "pipeline");
}

cc::result<sg::raytracing_pipeline_handle> dx12_context::try_create_raytracing_pipeline(
    sg::raytracing_pipeline_description const& desc,
    sg::lifetime_scope scope)
{
    auto dx = std::dynamic_pointer_cast<dx12_pipeline_layout const>(desc.layout);
    CC_ASSERT(dx != nullptr, "pipeline_layout is not a dx12 pipeline_layout");
    return note_device_loss_on_error(
        cc::result<sg::raytracing_pipeline_handle>(create_dx12_raytracing_pipeline(desc, cc::move(dx), scope)),
        "create_raytracing_pipeline");
}

cc::result<sg::raytracing_shader_table_handle> dx12_context::try_create_raytracing_shader_table(
    sg::raytracing_shader_table_description const& desc,
    sg::lifetime_scope scope)
{
    return note_device_loss_on_error(
        cc::result<sg::raytracing_shader_table_handle>(create_dx12_raytracing_shader_table(desc, scope)),
        "create_raytracing_shader_table");
}

cc::result<sg::binding_group_handle> dx12_context::try_create_binding_group(sg::binding_group_layout_handle layout,
                                                                            cc::span<sg::named_view const> views,
                                                                            cc::span<sg::named_sampler const> samplers,
                                                                            sg::lifetime_scope scope)
{
    auto dx = std::dynamic_pointer_cast<dx12_binding_group_layout const>(cc::move(layout));
    CC_ASSERT(dx != nullptr, "binding_group_layout is not a dx12 binding_group_layout");
    // NOTE: a binding_group cc::error is usually a wiring/exhaustion failure, not device loss — but
    // consult the device anyway so a loss during descriptor writes is still recorded.
    return note_device_loss_on_error(
        cc::result<sg::binding_group_handle>(create_dx12_binding_group(cc::move(dx), views, samplers, scope)),
        "create_binding_group");
}

cc::result<sg::binding_group_handle> dx12_context::try_create_binding_group(sg::binding_group_layout_handle layout,
                                                                            cc::span<sg::slotted_view const> views,
                                                                            cc::span<sg::named_sampler const> samplers,
                                                                            sg::lifetime_scope scope)
{
    auto dx = std::dynamic_pointer_cast<dx12_binding_group_layout const>(cc::move(layout));
    CC_ASSERT(dx != nullptr, "binding_group_layout is not a dx12 binding_group_layout");
    return note_device_loss_on_error(
        cc::result<sg::binding_group_handle>(dx12_binding_group::create(*this, dx, views, samplers, scope)),
        "create_binding_group");
}

cc::result<sg::staging_binding_group_handle> dx12_context::try_create_staging_binding_group(
    sg::binding_group_layout_handle layout,
    int unbounded_capacity,
    sg::lifetime_scope scope)
{
    auto dx = std::dynamic_pointer_cast<dx12_binding_group_layout const>(cc::move(layout));
    CC_ASSERT(dx != nullptr, "binding_group_layout is not a dx12 binding_group_layout");
    return note_device_loss_on_error(cc::result<sg::staging_binding_group_handle>(
                                         create_dx12_staging_binding_group(cc::move(dx), unbounded_capacity, scope)),
                                     "create_staging_binding_group");
}
} // namespace sg::backend::dx12

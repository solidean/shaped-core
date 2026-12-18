#include "compile_to_text.hh"

#include <clean-core/string/format.hh>
#include <shaped-graphics-language/check/reserved_bindings.hh>
#include <shaped-graphics-language/check/resources.hh>
#include <shaped-graphics-language/driver/impl/describe_binding.hh>
#include <shaped-graphics-language/driver/impl/emit_text.hh>
#include <shaped-graphics-language/driver/impl/front_end.hh>
#include <shaped-graphics-language/emit/impl/dialect.hh>
#include <shaped-graphics-language/emit/impl/plan.hh>
#include <shaped-graphics-language/float_environment.hh>
#include <shaped-graphics-language/legalize/impl/polyfill.hh>
#include <shaped-graphics-language/legalize/legalize.hh>
#include <shaped-graphics-language/test/run_tests.hh>

using namespace sgl;

namespace
{
/// Whether the code of `legal` reaches slot `member` of `binding`: a resource by its position, a block by -1.
/// Every plain member reaches its binding's block, and every member of an `@inline` binding reaches that one block.
bool is_reached(check::checked_module const& m, check::flat_entry_point const& legal, check::symbol_id binding, i32 member)
{
    auto const& info = m.bindings[m.at(binding).info];
    auto const members = m.at(info.members);
    for (auto const& x : legal.exprs)
    {
        auto const* const b = x.node.try_as<check::flat_binding_member>();
        if (b == nullptr || b->binding != binding)
            continue;
        auto const is_resource = !info.is_inline && m.takes_own_slot(members[b->member]);
        if ((is_resource ? b->member : -1) == member)
            return true;
    }
    return false;
}

/// Every slot the entry point's text declares, as `sgl describe` numbers and names them.
cc::vector<interface_binding> interface_of(check::checked_module const& m,
                                           check::flat_entry_point const& legal,
                                           cc::span<emit::bound_name const> bound_names,
                                           emit::numbering const* numbering)
{
    auto const emitted_of = [&](cc::string_view host) -> cc::string
    {
        for (auto const& b : bound_names)
            if (b.host == host)
                return b.emitted;
        return cc::string(host);
    };

    auto result = cc::vector<interface_binding>();
    auto group = 0;
    for (auto const id : legal.bindings)
    {
        auto const& s = m.at(id);
        // workgroup memory takes no group, and no host binds it
        if (m.bindings[s.info].is_workgroup)
            continue;
        auto const is_inline = m.bindings[s.info].is_inline;
        auto const described = driver::impl::describe_binding(m, s, m.foreign_module_of(id));
        if (is_inline || described.block_slot == 0)
            result.push_back({.name = m.qualified_name_of(id),
                              .emitted = emitted_of(m.qualified_name_of(id)),
                              .kind = described_member_kind::constant,
                              .is_inline = is_inline,
                              .group = is_inline ? -1 : group,
                              .slot = 0,
                              .is_used = is_reached(m, legal, id, -1),
                              .block_size = described.block_size});
        if (is_inline)
            continue;
        for (auto i = isize(0); i < described.members.size(); ++i)
        {
            auto const& member = described.members[i];
            if (member.kind == described_member_kind::constant)
                continue;
            // CHK-539: a block of its own, which every target and sg take as any constant buffer
            if (member.kind == described_member_kind::constants_buffer)
            {
                result.push_back({.name = member.host_name,
                                  .emitted = emitted_of(member.host_name),
                                  .kind = described_member_kind::constant,
                                  .group = group,
                                  .slot = member.slot,
                                  .is_used = is_reached(m, legal, id, i32(i)),
                                  .block_size = member.size});
                continue;
            }
            result.push_back({.name = member.host_name,
                              .emitted = emitted_of(cc::format("{}.{}", m.qualified_name_of(id), member.name)),
                              .kind = member.kind,
                              .group = group,
                              .slot = member.slot,
                              .count = member.count,
                              .is_used = is_reached(m, legal, id, i32(i)),
                              .access = member.access,
                              .texture_dimension = member.texture_dimension,
                              .sample_type = member.sample_type,
                              .image_format = member.image_format,
                              .sampler_type = member.sampler_type});
        }
        ++group;
    }
    for (auto const id : driver::impl::file_samplers_of(m, legal))
    {
        auto const described = driver::impl::describe_file_sampler(m, id);
        // LINK-6: under a link, the host binds it by the name the group's map gives it, a program file's own too
        auto name = described.name;
        if (numbering != nullptr)
            for (auto const& n : numbering->samplers)
                if (n.symbol == id && !n.name.empty())
                    name = n.name;
        result.push_back({.name = cc::move(name),
                          .emitted = emitted_of(described.name),
                          .kind = described_member_kind::sampler,
                          .is_file_sampler = true,
                          .group = -1,
                          .slot = emit::sampler_slot(m, numbering, id),
                          .is_used = true,
                          .sampler_type = described.sampler_type});
    }
    return result;
}

/// `level`'s name as `@float` spells it.
cc::string_view float_level_name(check::float_level level)
{
    switch (level)
    {
    case check::float_level::fast:
        return "fast";
    case check::float_level::specials:
        return "specials";
    case check::float_level::precise:
        return "precise";
    case check::float_level::ieee:
        return "ieee";
    }
    return "fast";
}

/// EMIT-185: the strictest float guarantee `target`'s compile keeps today.
check::float_level kept_float_level(emit::target target)
{
    switch (target)
    {
    case emit::target::hlsl_dx12:
        return check::float_level::ieee;
    // safe math keeps the specials and the order, and flushes denormals, read and written (measured on an M4)
    case emit::target::msl:
        return check::float_level::precise;
    // DXC's -Gis writes SignedZeroInfNanPreserve and NoContraction on every float operation, and -denorm preserve
    // writes DenormPreserve, each behind the device property it needs
    case emit::target::hlsl_vulkan:
        return check::float_level::ieee;
    // nothing a shader says reaches Tint's or Naga's float handling
    case emit::target::wgsl:
        return check::float_level::fast;
    }
    return check::float_level::fast;
}

/// What a refusal calls a polyfill form, as `emit::mesh_form` names it.
[[nodiscard]] cc::string_view mesh_form_name(emit::mesh_form form)
{
    switch (form)
    {
    case emit::mesh_form::native:
        return "native";
    case emit::mesh_form::compute:
        return "compute";
    case emit::mesh_form::scan:
        return "scan";
    case emit::mesh_form::launched:
        return "launched";
    case emit::mesh_form::vertex_fetch:
        return "vertex_fetch";
    case emit::mesh_form::mesh:
        return "mesh";
    }
    return "native";
}

} // namespace

cc::result<sgl::emitted_source, cc::string> sgl::driver::impl::emit_text(front_end const& front,
                                                                         check::flat_entry_point const& e,
                                                                         emit::target target,
                                                                         bool line_directives,
                                                                         bool diagnostics,
                                                                         check::undefined_guard guards_undefined,
                                                                         bool asks_software_trace,
                                                                         bool weakens_float,
                                                                         check::float_level float_floor,
                                                                         check::feature_set device_features,
                                                                         cc::span<check::feature_fill const> fills,
                                                                         check::core_fills core,
                                                                         emit::native_route native,
                                                                         emit::debug_info native_debug_info,
                                                                         emit::mesh_form mesh,
                                                                         check::flat_entry_point const* polyfill_vertex,
                                                                         check::flat_entry_point const* polyfill_task,
                                                                         check::flat_entry_point const* polyfill_control,
                                                                         emit::numbering const* numbering)
{
    // EMIT-128: a polyfill form is sg's to draw, its vertex half counting from a draw sg makes, indirectly too, which no
    // host of the root-constant fill makes (EMIT-271)
    if (mesh != emit::mesh_form::native && target == emit::target::hlsl_dx12
        && core.draw_start == check::fill::root_constant)
        return cc::error(cc::format("{}: error: unsupported: the {} polyfill form of {} entry point '{}' under the "
                                    "root_constant fill of draw_start, which no polyfill form takes: sg draws them, "
                                    "indirectly too\n",
                                    front.source_name, mesh_form_name(mesh), check::stage_name(e.entry_stage), e.name));
    // CHK-524: a polyfilled mesh stage that writes values per primitive hands them on in one struct beside its vertex's,
    // which its vertex half returns and its pixel stage takes, and which a copy of the module holds
    auto corner_module = cc::optional<check::checked_module>();
    auto corner = check::type_id::none;
    if (mesh == emit::mesh_form::vertex_fetch
        && (e.entry_stage == check::stage::mesh || e.entry_stage == check::stage::pixel))
        if (auto const parts = check::mesh_corner_parts_of(front.module, e); check::is_valid(parts.primitive))
        {
            corner_module = front.module;
            corner = check::add_mesh_corner(corner_module.value(), parts);
        }
    // CHK-525: a geometry stage's mesh route writes to a `mesh_output` of its stream's vertex, which a copy of the
    // module holds, with the bounds of a workgroup's slots on the geometry function
    auto mesh_route_layout = cc::optional<check::mesh_polyfill_layout>();
    auto mesh_parts = check::geometry_mesh_parts();
    if (mesh == emit::mesh_form::mesh && e.entry_stage == check::stage::geometry)
    {
        auto const layout = check::geometry_polyfill_layout_of(front.module, e);
        if (layout.has_error())
            return cc::error(cc::format("{}: error: unsupported: {}\n", front.source_name, layout.error()));
        mesh_route_layout = layout.value();
        corner_module = front.module;
        mesh_parts = check::add_geometry_mesh_output(corner_module.value(), e, layout.value());
    }
    auto const& m = corner_module.has_value() ? corner_module.value() : front.module;
    auto const source_name = front.source_name;
    // CHK-525: a polyfilled geometry stage's compute half is its pipeline's vertex stage and itself as one compute
    // entry point; each is legalized to be grafted, and what they make is legalized below as any entry point is
    auto polyfill_layout = cc::optional<check::mesh_polyfill_layout>();
    auto fused = cc::optional<check::flat_entry_point>();
    if (mesh_route_layout.has_value())
    {
        if (polyfill_vertex == nullptr)
            return cc::error(cc::format("{}: error: the mesh route of geometry entry point '{}' runs its pipeline's "
                                        "vertex stage, and none was named\n",
                                        source_name, e.name));
        auto const graft = check::legalize_options{.is_emulated = target == emit::target::wgsl || asks_software_trace,
                                                   .lowers_asserts = diagnostics};
        auto made = check::geometry_as_mesh(m, check::legalize(m, *polyfill_vertex, graft),
                                            check::legalize(m, e, graft), mesh_route_layout.value(), mesh_parts);
        if (made.has_error())
            return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, made.error()));
        fused = cc::move(made.value());
        // reported as a polyfill's layout is, so a host draws the list of the kind the stage writes
        polyfill_layout = mesh_route_layout.value();
        // what comes back is a mesh entry point, which every target with mesh shaders writes as it is
        mesh = emit::mesh_form::native;
    }
    else if (mesh != emit::mesh_form::native && e.entry_stage == check::stage::geometry)
    {
        auto const layout = check::geometry_polyfill_layout_of(m, e);
        if (layout.has_error())
            return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, layout.error()));
        polyfill_layout = layout.value();
        if (mesh == emit::mesh_form::compute)
        {
            if (polyfill_vertex == nullptr)
                return cc::error(cc::format("{}: error: the compute half of geometry entry point '{}' runs its "
                                            "pipeline's "
                                            "vertex stage, and none was named\n",
                                            source_name, e.name));
            auto const graft = check::legalize_options{.is_emulated = target == emit::target::wgsl || asks_software_trace,
                                                       .lowers_asserts = diagnostics};
            auto made = check::geometry_as_compute(m, check::legalize(m, *polyfill_vertex, graft),
                                                   check::legalize(m, e, graft));
            if (made.has_error())
                return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, made.error()));
            fused = cc::move(made.value());
        }
    }
    // CHK-527: a polyfilled tessellation's control stage runs with its pipeline's vertex stage, and its evaluation stage
    // reads what the control stage wrote; both are grafted as the geometry stage is
    auto tessellation_layout = cc::optional<check::tessellation_polyfill_layout>();
    auto const is_tessellation
        = e.entry_stage == check::stage::tessellation_control || e.entry_stage == check::stage::tessellation_evaluation;
    if (mesh != emit::mesh_form::native && is_tessellation)
    {
        auto const* const control = e.entry_stage == check::stage::tessellation_control ? &e : polyfill_control;
        // the evaluation stage's vertex half reads its points back alone, and needs no control stage
        if (control == nullptr && mesh == emit::mesh_form::vertex_fetch)
        {
            // CHK-571: the vertex half would write them, which no polyfill does yet
            if (check::impl::holds_clip_distances(m, e.result))
                return cc::error(cc::format("{}: error: unsupported: {}'s result holds clip distances, which the "
                                            "polyfill does not carry yet\n",
                                            source_name, e.name));
            auto const leaves = check::impl::leaves_of(m, e.result);
            if (leaves.has_error())
                return cc::error(cc::format("{}: error: unsupported: {}'s result holds a '{}', which no word holds\n",
                                            source_name, e.name, leaves.error()));
            tessellation_layout = check::tessellation_polyfill_layout{.vertex_words = i32(leaves.value().size())};
        }
        else if (control == nullptr)
            return cc::error(cc::format("{}: error: the polyfilled tessellation evaluation entry point '{}' reads what "
                                        "its pipeline's control stage wrote, and none was named\n",
                                        source_name, e.name));
        else
        {
            auto const* const evaluation = e.entry_stage == check::stage::tessellation_evaluation ? &e : nullptr;
            auto const layout = check::tessellation_polyfill_layout_of(m, *control, evaluation);
            if (layout.has_error())
                return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, layout.error()));
            tessellation_layout = layout.value();
        }
        auto const graft = check::legalize_options{.is_emulated = target == emit::target::wgsl || asks_software_trace,
                                                   .lowers_asserts = diagnostics};
        if (mesh == emit::mesh_form::compute && e.entry_stage == check::stage::tessellation_control)
        {
            if (polyfill_vertex == nullptr)
                return cc::error(cc::format("{}: error: the compute half of tessellation control entry point '{}' "
                                            "runs its pipeline's vertex stage, and none was named\n",
                                            source_name, e.name));
            // CHK-304: the factors the evaluation stage reads back are capped, as a native tessellator's are
            auto made = check::tessellation_as_compute(m, check::legalize(m, *polyfill_vertex, graft),
                                                       check::with_capped_factors(m, check::legalize(m, e, graft)));
            if (made.has_error())
                return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, made.error()));
            fused = cc::move(made.value());
        }
        else if (mesh == emit::mesh_form::compute)
        {
            CC_ASSERT(control != nullptr, "an evaluation stage's compute half was refused above without its control "
                                          "stage");
            auto made = check::tessellation_evaluation_as_compute(m, check::legalize(m, *control, graft),
                                                                  check::legalize(m, e, graft));
            if (made.has_error())
                return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, made.error()));
            fused = cc::move(made.value());
        }
    }
    auto const& source_entry = fused.has_value() ? fused.value() : e;
    // CHK-435: the request's floor raises the entry point as if it stated that level, and then names no function
    auto const is_raised_by_floor = u8(float_floor) > u8(source_entry.float_guarantee);
    auto const raised_by = is_raised_by_floor                            ? cc::string()
                         : check::is_valid(source_entry.float_raised_by) ? m.at(source_entry.float_raised_by).name
                                                                         : cc::string();
    auto const asked_by = is_raised_by_floor ? cc::string("the request's float floor") : cc::format("'{}'", raised_by);
    auto float_guarantee = is_raised_by_floor ? float_floor : source_entry.float_guarantee;
    // EMIT-185: a guarantee the target cannot keep is refused, unless the host weakened it on WebGPU
    auto weakened = cc::string();
    if (u8(float_guarantee) > u8(kept_float_level(target)))
    {
        if (target != emit::target::wgsl || !weakens_float)
            return cc::error(cc::format("{}: error: float-guarantee-not-kept: entry point '{}' needs @float(.{}), "
                                        "which {} asks for, and {} keeps no more than .{}\n",
                                        source_name, source_entry.name, float_level_name(float_guarantee), asked_by,
                                        emit::to_string(target), float_level_name(kept_float_level(target))));
        weakened
            = cc::format("{}: warning: float-guarantee-weakened: entry point '{}' needs @float(.{}), which {} asks "
                         "for, and runs at .fast on {}, as the host allowed",
                         source_name, e.name, float_level_name(float_guarantee), asked_by, emit::to_string(target));
        float_guarantee = check::float_level::fast;
    }
    // what the native routes lower each float operation at, as the source's own `@float` would have set it
    auto entry = source_entry;
    if (is_raised_by_floor)
    {
        entry.float_guarantee = float_floor;
        entry.float_raised_by = check::symbol_id::none;
    }
    // the floor raises every operation, those of a function stating a level below it too
    if (u8(float_floor) > u8(entry.float_base))
        entry.float_base = float_floor;
    // EMIT-185: vulkan keeps a level through execution modes the device must have
    if (target == emit::target::hlsl_vulkan && float_guarantee != check::float_level::fast)
        entry.features.set(check::feature::float_specials);
    if (target == emit::target::hlsl_vulkan && float_guarantee == check::float_level::ieee)
        entry.features.set(check::feature::float_denormals);
    // The check pass writes the structured form, and a target prints the core form.
    // WebGPU traces through the emulated form of a trace, and every other target through its native query, unless the
    // compile asks for software on HLSL (EMIT-135).
    auto const software_trace = asks_software_trace;
    // LEGAL-63, LEGAL-64: without diagnostics the text holds no print and no assert, and with them both write a record
    auto const files = driver::impl::module_files_of(front);
    auto names = cc::vector<cc::string_view>();
    for (auto i = isize(0); i < files.size(); ++i)
        names.push_back(front.name_of(i));
    // EMIT-183: a stage that cannot write the window ends a failed assert all the same, and drops what it would log
    auto const writes_records = diagnostics
                             && check::reaches_reserved(*check::reserved_binding_named("sg_debug"), target,
                                                        entry.entry_stage, device_features);
    // LINK-5: each callable base resolved to the section written for, before anything folds the index
    emit::resolve_callable_bases(m, entry, numbering);
    auto const legal = check::legalize(m, entry,
                                       {.is_emulated = target == emit::target::wgsl || software_trace,
                                        .erases_prints = !writes_records,
                                        .lowers_asserts = diagnostics,
                                        .expands_prints = writes_records,
                                        .expands_workgroup = true,
                                        .workgroup_starts_zeroed = target == emit::target::wgsl,
                                        .files = files,
                                        .names = names,
                                        .guards_undefined = guards_undefined});
    // CHK-524: a polyfilled mesh entry point is written, reflected and described as the form it becomes
    auto mesh_layout = polyfill_layout;
    auto form = legal;
    // CHK-304: a native tessellator takes factors up to 64, so a control stage's `max_factor` caps what it returns
    if (legal.entry_stage == check::stage::tessellation_control)
        form = check::with_capped_factors(m, legal);
    if (mesh == emit::mesh_form::vertex_fetch && legal.entry_stage == check::stage::geometry)
        form = check::geometry_as_vertex_fetch(m, legal);
    if (mesh == emit::mesh_form::vertex_fetch && legal.entry_stage == check::stage::tessellation_evaluation)
        form = check::tessellation_as_vertex_fetch(m, legal);
    // CHK-524: the records a polyfilled task stage writes, which its compute form and a launched mesh stage's agree on
    auto task_layout = cc::optional<check::task_polyfill_layout>();
    if (mesh != emit::mesh_form::native && (legal.entry_stage == check::stage::task || polyfill_task != nullptr))
    {
        auto const layout = check::task_polyfill_layout_of(m, polyfill_task != nullptr ? *polyfill_task : e);
        if (layout.has_error())
            return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, layout.error()));
        task_layout = layout.value();
    }
    if (mesh == emit::mesh_form::compute && legal.entry_stage == check::stage::task)
        form = check::task_as_compute(m, legal);
    if (mesh != emit::mesh_form::native && legal.entry_stage == check::stage::mesh)
    {
        // the vertex half reads no payload, so only a task stage's records carry one; with none named, the scan and
        // the launched form number the one record of an indirect draw
        auto const layout
            = check::mesh_polyfill_layout_of(m, legal, mesh == emit::mesh_form::vertex_fetch || task_layout.has_value());
        if (layout.has_error())
            return cc::error(cc::format("{}: error: unsupported: {}\n", source_name, layout.error()));
        if ((mesh == emit::mesh_form::scan || mesh == emit::mesh_form::launched) && !task_layout.has_value())
            task_layout = check::task_polyfill_layout{};
        mesh_layout = layout.value();
        form = mesh == emit::mesh_form::compute || mesh == emit::mesh_form::launched
                 ? check::mesh_as_compute(m, legal, task_layout.has_value() ? &task_layout.value() : nullptr)
             : mesh == emit::mesh_form::scan ? check::mesh_task_scan(m, legal, task_layout.value())
                                             : check::mesh_as_vertex_fetch(m, legal, corner);
    }
    if (mesh == emit::mesh_form::vertex_fetch && legal.entry_stage == check::stage::pixel && check::is_valid(corner))
        form = check::pixel_after_mesh_polyfill(m, legal, corner);
    auto emitted = emit::emit_entry_point(m, form, target,
                                          {.numbering = numbering,
                                           .files = files,
                                           .names = names,
                                           .write_directives = line_directives,
                                           .diagnostics = diagnostics,
                                           .device_features = device_features,
                                           .fills = fills,
                                           .core = core,
                                           .software_trace = software_trace,
                                           .native = native,
                                           .native_debug_info = native_debug_info,
                                           .float_guarantee = float_guarantee});
    if (!emitted.has_text())
    {
        auto text = cc::string();
        for (auto const& error : emitted.errors)
            text.appendf("{}: error: {}: {}\n", source_name, emit::to_string(error.kind), error.detail);
        return cc::error(cc::move(text));
    }
    auto result = sgl::emitted_source{
        .text = cc::move(emitted.text),
        .spirv = cc::move(emitted.spirv),
        .dxil = cc::move(emitted.dxil),
        .native_gap = cc::move(emitted.native_gap),
        .signature = cc::move(emitted.signature),
        .stage = form.entry_stage,
        .entry_point = cc::move(emitted.entry_point),
        .bindings = interface_of(m, form, emitted.bound_names, numbering),
        .color_targets = emitted.color_targets,
        .target_struct = cc::move(emitted.target_struct),
        .features = mesh_layout.has_value() || task_layout.has_value() || tessellation_layout.has_value()
                      ? form.features
                      : entry.features,
        .options = driver::impl::option_names_of(m, e),
        .footprint = check::footprint_of(m, form),
        .layouts = cc::move(emitted.layouts),
        .lines = cc::move(emitted.lines),
        .debug_sites = cc::move(emitted.debug_sites),
        .mesh_layout = mesh_layout,
        .task_layout = task_layout,
        .tessellation_layout = tessellation_layout};
    for (auto const name : names)
        result.line_files.push_back(cc::string(name));
    for (auto const id : form.reserved)
        result.reserved.push_back(m.at(id).name);
    // A module's `@pixel struct` is named as the program names it, `m.target`, which tells the host it is that module's.
    if (!result.target_struct.empty() && check::is_valid(e.result))
        result.target_struct = driver::impl::host_type_name_of(m, e.result);
    // EMIT-268 to EMIT-270: what the entry point's own signature hands its pipeline, as `describe` reports it, whatever
    // form the text took
    auto facts = driver::impl::entry_interface_of(m, e);
    result.vertex_input = cc::move(facts.vertex_input);
    result.vertex_attributes = cc::move(facts.vertex_attributes);
    result.payload = cc::move(facts.payload);
    result.payload_shape = cc::move(facts.payload_shape);
    result.payload_size = facts.payload_size;
    result.attributes = cc::move(facts.attributes);
    result.attributes_shape = cc::move(facts.attributes_shape);
    result.attribute_size = facts.attribute_size;
    for (auto axis = 0; axis < 3; ++axis)
        result.workgroup[axis] = form.workgroup[axis];
    result.is_dispatched_by_threads = form.is_auto_workgroup;
    result.preferred_subgroup_size = e.preferred_subgroup_size;
    // EMIT-264: the model is the most any feature needs in its fill, and either core construct written natively
    for (auto i = isize(0); i < check::k_feature_count; ++i)
        if (auto const f = check::feature(i); result.features.has(f))
            if (auto const needs = check::dxil_shader_model_of(f, check::fill_of(fills, f));
                result.dxil_shader_model < needs)
                result.dxil_shader_model = needs;
    if (emitted.reads_draw_start
        && result.dxil_shader_model < check::dxil_shader_model_of(check::core_construct::draw_start, check::fill::native))
        result.dxil_shader_model = check::dxil_shader_model_of(check::core_construct::draw_start, check::fill::native);
    if (emitted.states_wave_size_range
        && result.dxil_shader_model < check::dxil_shader_model_of(check::core_construct::wave_size, check::fill::native))
        result.dxil_shader_model = check::dxil_shader_model_of(check::core_construct::wave_size, check::fill::native);
    if (emitted.states_payload_qualifiers && result.dxil_shader_model < check::dxil_shader_model{.minor = 7})
        result.dxc_args.push_back(cc::string("-enable-payload-qualifiers"));
    // EMIT-265: an nvapi fill talks to NVIDIA's driver through a counter UAV, which the host lays out and binds itself
    if (emitted.writes_nvapi)
    {
        result.needs_nvapi_header = result.dxil.empty();
        result.bindings.push_back({.name = "nvapi_extension",
                                   .emitted = "g_NvidiaExt",
                                   .kind = described_member_kind::buffer,
                                   .is_reserved = true,
                                   .reserved = reserved_slot::nvapi_extension,
                                   .group = check::k_nvapi_space,
                                   .slot = check::k_nvapi_register,
                                   .is_used = true,
                                   .stride = check::k_nvapi_record_bytes,
                                   .has_counter = true,
                                   .access = "read_write"});
    }
    // EMIT-271: the root-constant fill reads the draw's start from a block the host lays out and writes itself, listed
    // wherever the entry takes the start, and used where it reads it
    if (emitted.declares_draw_start)
        result.bindings.push_back({.name = "draw_start",
                                   .emitted = cc::string(emit::impl::k_draw_start_global),
                                   .kind = described_member_kind::constant,
                                   .is_reserved = true,
                                   .reserved = reserved_slot::draw_start,
                                   .group = check::k_draw_start_space,
                                   .slot = check::k_draw_start_register,
                                   .is_used = emitted.reads_declared_draw_start,
                                   .block_size = check::k_draw_start_bytes});
    // EMIT-272: every vulkan trace of SGL's reads its structure's address from a block sg lays out and fills, listed
    // wherever the output declares it, and used where a trace reads it
    if (emitted.declares_acceleration_addresses)
    {
        auto const& at = check::reserved_binding_named("sg_acceleration_addresses")->targets[u8(target)];
        result.bindings.push_back({.name = "acceleration_addresses",
                                   .emitted = emitted.acceleration_addresses_global,
                                   .kind = described_member_kind::constant,
                                   .is_reserved = true,
                                   .reserved = reserved_slot::acceleration_addresses,
                                   .group = at.group,
                                   .slot = at.slot,
                                   .is_used = emitted.reads_acceleration_addresses,
                                   .block_size = check::k_acceleration_address_bytes});
    }
    // EMIT-266: what the entry consulted, each with what this target offers for it
    // EMIT-282: an entry point that keeps a narrowing conversion's rounding consults whether the driver folds it,
    // which only the level settled here says
    auto consulted = e.consulted;
    if (u8(float_guarantee) >= u8(check::float_level::precise)
        && (entry.features.has(check::feature::shader_f16) || entry.features.has(check::feature::shader_f64)))
        consulted.set(check::feature::float_round_trip_workaround);
    // EMIT-307: an entry point whose SPIR-V holds a table of rows with a float3 before a scalar consults how to write it
    if (emitted.holds_float3_table)
        consulted.set(check::feature::float3_table_workaround);
    // an entry point whose DXIL traces a ray query consults how to write the loads its branches hold after it
    if (emitted.traces_ray_query)
        consulted.set(check::feature::ray_query_load_workaround);
    for (auto i = isize(0); i < check::k_feature_count; ++i)
        if (auto const f = check::feature(i); consulted.has(f))
        {
            auto axis = sgl::variant_axis{.f = f};
            for (auto const how : emit::fills_of(target, f))
                axis.fills.push_back(how);
            result.axes.push_back(cc::move(axis));
        }
    result.unshadowed_bytes = legal.unshadowed_bytes;
    result.float_guarantee = float_guarantee;
    if (float_guarantee != check::float_level::fast)
    {
        result.float_raised_by = raised_by;
        result.is_float_raised_by_floor = is_raised_by_floor;
    }
    if (!weakened.empty())
        result.warnings.push_back(cc::move(weakened));
    return result;
}

void sgl::driver::impl::add_source_facts(cc::result<emitted_source, cc::string>& text,
                                         front_end const& front,
                                         check::flat_entry_point const& e)
{
    if (!text.has_value())
        return;
    for (auto const name : front.reached_library_names)
        text.value().library_files.push_back(cc::string(name));
    text.value().modules = front.reached_modules;
    // the program's warnings come before what the compile of `e` itself warned of
    auto warnings = front.warnings_of(e.function);
    for (auto& w : text.value().warnings)
        warnings.push_back(cc::move(w));
    text.value().warnings = cc::move(warnings);
}

cc::result<sgl::emitted_source, cc::string> sgl::compile_to_text(text_request const& request)
{
    // EVAL-153: no host thread's float environment changes what a fold or a run computes
    sgl::ieee_float_scope const float_scope;
    // CHK-426: an inlined body reads the target and the device as this compile's.
    // Only the entry points this compile writes are built, since every other one would be built and dropped; a run of
    // the source's tests judges every entry point's expectations, so it builds them all.
    auto built = cc::vector<cc::string_view>();
    if (!request.run_tests)
        for (auto const name :
             {request.entry_point, request.polyfill_vertex, request.polyfill_task, request.polyfill_control})
            if (!name.empty())
                built.push_back(name);
    auto const check_source = [&](cc::span<cc::string_view const> entry_points)
    {
        return driver::impl::run_front_end(request.source, request.source_name, request.library, request.options,
                                           emit::compile_target_of(request.target, request.device_features),
                                           entry_points);
    };
    auto front = check_source(built);
    if (!front.errors.empty())
        return cc::error(front.errors);
    // an entry point the source does not hold is reported by a check of the whole source, which names those it holds
    auto const holds = [&](check::checked_module const& checked)
    {
        for (auto const& e : checked.entry_points)
            if (e.name == request.entry_point)
                return true;
        for (auto i = isize(0); i < checked.internal_entry_points.size(); ++i)
            if (checked.internal_entry_points[i].name == request.entry_point)
                return true;
        return false;
    };
    if (!built.empty() && !holds(front.module))
    {
        front = check_source({});
        if (!front.errors.empty())
            return cc::error(front.errors);
    }
    auto const& m = front.module;

    if (request.run_tests)
    {
        // CHK-354: a test runs with every option at its default, so the compile's values need a check of their own
        auto const defaults = request.options.empty()
                                ? cc::optional<driver::impl::front_end>()
                                : cc::optional<driver::impl::front_end>(driver::impl::run_front_end(
                                      request.source, request.source_name, request.library));
        auto const& tested = defaults.has_value() ? defaults.value() : front;
        auto failed = cc::string();
        for (auto const& r :
             test::run_tests(tested.module, driver::impl::module_files_of(tested), {.file = tested.program_file()}))
            if (!r.is_passed())
                failed += driver::impl::format_located(tested, test::diagnostic_of(tested.module, r));
        if (!failed.empty())
            return cc::error(cc::move(failed));
    }

    auto const* found = static_cast<check::flat_entry_point const*>(nullptr);
    for (auto const& candidate : m.entry_points)
        if (candidate.name == request.entry_point)
            found = &candidate;
    // CHK-527: a polyfill's own pass, which the prelude declares and no program lists
    if (found == nullptr)
        for (auto i = isize(0); i < m.internal_entry_points.size(); ++i)
            if (m.internal_entry_points[i].name == request.entry_point)
                found = &m.internal_entry_points[i];

    if (found == nullptr)
    {
        // CHK-403: one that expects a diagnostic is judged by it, and is no missing entry point
        if (front.expectation_of(request.entry_point) != nullptr)
            return cc::error(cc::format("{}: error: entry point '{}' expects a diagnostic, so it is never built\n",
                                        request.source_name, request.entry_point));
        // CHK-402: an entry point whose own body did not check has no flat tree, and its errors say why
        for (auto i = isize(0); i < m.symbols.size(); ++i)
            if (auto const& s = m.symbols[i]; s.kind == check::symbol_kind::function && s.name == request.entry_point
                                              && s.file == front.program_file())
                if (auto own = front.errors_of(check::symbol_id(i)); !own.empty())
                    return cc::error(cc::move(own));
        auto held = cc::string();
        for (auto const& e : m.entry_points)
            held.appendf("{}{} '{}'", held.empty() ? "" : ", ", check::stage_name(e.entry_stage), e.name);
        return cc::error(cc::format("{}: error: no entry point named '{}' (the source holds: {})\n", request.source_name,
                                    request.entry_point, held.empty() ? cc::string_view("none") : cc::string_view(held)));
    }

    auto const& e = *found;
    if (request.stage != check::stage::none && e.entry_stage != request.stage)
        return cc::error(cc::format("{}: error: entry point '{}' is a {} entry point, and a {} one was asked for\n",
                                    request.source_name, e.name, check::stage_name(e.entry_stage),
                                    check::stage_name(request.stage)));
    // CHK-402: what was judged of another entry point's body is no error of this one
    if (auto own = front.errors_of(e.function); !own.empty())
        return cc::error(cc::move(own));
    // CHK-525: the vertex stage a polyfilled geometry stage's compute half runs
    auto const* polyfill_vertex = static_cast<check::flat_entry_point const*>(nullptr);
    if (!request.polyfill_vertex.empty())
    {
        for (auto const& v : m.entry_points)
            if (v.name == request.polyfill_vertex && v.entry_stage == check::stage::vertex)
                polyfill_vertex = &v;
        if (polyfill_vertex == nullptr)
            return cc::error(cc::format("{}: error: no vertex entry point named '{}'\n", request.source_name,
                                        request.polyfill_vertex));
    }
    // CHK-524: the task stage that launches a polyfilled mesh stage, whose records its compute half and scan read
    auto const* polyfill_task = static_cast<check::flat_entry_point const*>(nullptr);
    if (!request.polyfill_task.empty())
    {
        for (auto const& t : m.entry_points)
            if (t.name == request.polyfill_task && t.entry_stage == check::stage::task)
                polyfill_task = &t;
        if (polyfill_task == nullptr)
            return cc::error(
                cc::format("{}: error: no task entry point named '{}'\n", request.source_name, request.polyfill_task));
    }
    // CHK-527: the control stage a polyfilled tessellation evaluation stage reads the patches of
    auto const* polyfill_control = static_cast<check::flat_entry_point const*>(nullptr);
    if (!request.polyfill_control.empty())
    {
        for (auto const& c : m.entry_points)
            if (c.name == request.polyfill_control && c.entry_stage == check::stage::tessellation_control)
                polyfill_control = &c;
        if (polyfill_control == nullptr)
            return cc::error(cc::format("{}: error: no tessellation control entry point named '{}'\n",
                                        request.source_name, request.polyfill_control));
    }
    auto result = driver::impl::emit_text(front, e, request.target, request.line_directives, request.diagnostics,
                                          request.guards_undefined, request.software_trace, request.weakens_float,
                                          request.float_floor, request.device_features, request.fills, request.core,
                                          request.native, request.native_debug_info, request.mesh, polyfill_vertex,
                                          polyfill_task, polyfill_control);
    driver::impl::add_source_facts(result, front, e);
    driver::impl::finish_warnings(result, request.source_name, e);
    return result;
}

void sgl::driver::impl::finish_warnings(cc::result<emitted_source, cc::string>& result,
                                        cc::string_view source_name,
                                        check::flat_entry_point const& e)
{
    // CHK-436 warns of code at `fast`, which a floor above it compiles none of, unless WebGPU weakened it back
    if (result.has_value() && result.value().is_float_raised_by_floor)
    {
        auto kept = cc::vector<cc::string>();
        for (auto& w : result.value().warnings)
            if (!w.contains(": warning: nan-test-at-fast:"))
                kept.push_back(cc::move(w));
        result.value().warnings = cc::move(kept);
    }
    if (result.has_value() && result.value().unshadowed_bytes > 0)
        result.value().warnings.push_back(cc::format(
            "{}: warning: workgroup-unshadowed: entry point '{}' holds {} bytes of workgroup memory, past what its "
            "shadow fits beside in 16384, so no read of it is tested for a store before it (LEGAL-69)",
            source_name, e.name, result.value().unshadowed_bytes));
}

cc::result<cc::vector<sgl::entry_text>, cc::string> sgl::compile_all_to_text(all_text_request const& request)
{
    // EVAL-153: no host thread's float environment changes what a fold or a run computes
    sgl::ieee_float_scope const float_scope;
    // EMIT-265: each fill on the targets that offer it, and one none of them offers is the request's error
    auto const offers = [](cc::span<check::fill const> offered, check::fill how)
    {
        for (auto const f : offered)
            if (f == how)
                return true;
        return false;
    };
    // and what no target could take, as the request's own error whichever targets offer the fill
    for (auto i = isize(0); i < request.fills.size(); ++i)
    {
        auto const& asked = request.fills[i];
        if (!request.device_features.has(asked.f))
            return cc::error(cc::format("{}: error: unsupported: a {} fill of {}, which the compile does not grant\n",
                                        request.source_name, check::name_of(asked.how), check::name_of(asked.f)));
        for (auto k = isize(0); k < i; ++k)
            if (request.fills[k].f == asked.f)
                return cc::error(cc::format("{}: error: unsupported: two fills of {}\n", request.source_name,
                                            check::name_of(asked.f)));
    }
    for (auto const& asked : request.fills)
    {
        auto is_offered = false;
        for (auto const t : request.targets)
            is_offered = is_offered || offers(emit::fills_of(t, asked.f), asked.how);
        if (!is_offered && !request.targets.empty())
            return cc::error(cc::format("{}: error: unsupported: a {} fill of {}, which none of the targets offers\n",
                                        request.source_name, check::name_of(asked.how), check::name_of(asked.f)));
    }
    for (auto const c : {check::core_construct::draw_start, check::core_construct::wave_size})
    {
        auto const how = c == check::core_construct::draw_start ? request.core.draw_start : request.core.wave_size;
        auto is_offered = false;
        for (auto const t : request.targets)
            is_offered = is_offered || offers(emit::fills_of(t, c), how);
        if (!is_offered && !request.targets.empty())
            return cc::error(cc::format("{}: error: unsupported: a {} fill of {}, which none of the targets offers\n",
                                        request.source_name, check::name_of(how), check::name_of(c)));
    }
    auto const fills_on = [&](emit::target t)
    {
        auto own = cc::vector<check::feature_fill>();
        for (auto const& asked : request.fills)
            if (offers(emit::fills_of(t, asked.f), asked.how))
                own.push_back(asked);
        return own;
    };
    auto const core_on = [&](emit::target t)
    {
        auto own = request.core;
        if (!offers(emit::fills_of(t, check::core_construct::draw_start), own.draw_start))
            own.draw_start = check::fill::native;
        if (!offers(emit::fills_of(t, check::core_construct::wave_size), own.wave_size))
            own.wave_size = check::fill::native;
        return own;
    };
    // CHK-426: each target is a check of its own, since an inlined body reads the target it is written for
    auto fronts = cc::vector<driver::impl::front_end>();
    for (auto const t : request.targets)
    {
        fronts.push_back(driver::impl::run_front_end(request.source, request.source_name, request.library, {},
                                                     emit::compile_target_of(t, request.device_features)));
        if (!fronts.back().errors.empty())
            return cc::error(fronts.back().errors);
    }
    auto result = cc::vector<entry_text>();
    if (fronts.empty())
        return result;
    for (auto i = isize(0); i < fronts.front().module.entry_points.size(); ++i)
        for (auto k = isize(0); k < request.targets.size(); ++k)
        {
            auto const& front = fronts[k];
            auto const& e = front.module.entry_points[i];
            // CHK-402: an entry point's own errors are that element's, and leave the others built
            auto own = front.errors_of(e.function);
            auto const fills = fills_on(request.targets[k]);
            auto text = own.empty()
                          ? driver::impl::emit_text(front, e, request.targets[k], false, false,
                                                    check::undefined_guard::none, false, false, check::float_level::fast,
                                                    request.device_features, fills, core_on(request.targets[k]))
                          : cc::result<emitted_source, cc::string>(cc::error(own));
            driver::impl::add_source_facts(text, front, e);
            result.push_back({.entry_point = e.name, .target = request.targets[k], .text = cc::move(text)});
        }
    return result;
}

cc::result<sgl::variant_key, cc::string> sgl::variant_key::of(cc::span<check::feature_fill const> fills,
                                                              check::core_fills core)
{
    auto key = variant_key();
    key._core = core;
    for (auto i = isize(0); i < check::k_feature_count; ++i)
    {
        auto named = 0;
        for (auto const& entry : fills)
            if (entry.f == check::feature(i))
            {
                if (++named == 2)
                    return cc::error(cc::format("a variant names {} twice", check::name_of(entry.f)));
                key._fills.push_back(entry);
            }
    }
    return key;
}

cc::string sgl::variant_key::to_string() const
{
    auto text = cc::string();
    for (auto const& entry : _fills)
        text.appendf("{}{}={}", text.empty() ? "" : ";", check::name_of(entry.f), check::name_of(entry.how));
    if (_core.draw_start != check::fill::native)
        text.appendf("{}draw_start={}", text.empty() ? "" : ";", check::name_of(_core.draw_start));
    if (_core.wave_size != check::fill::native)
        text.appendf("{}wave_size={}", text.empty() ? "" : ";", check::name_of(_core.wave_size));
    return text;
}

sgl::check::feature_set sgl::variant_key::granted() const
{
    auto result = check::feature_set();
    for (auto const& entry : _fills)
        result.set(entry.f);
    return result;
}

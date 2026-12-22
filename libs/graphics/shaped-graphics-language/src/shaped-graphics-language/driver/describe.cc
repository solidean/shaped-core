#include "describe.hh"

#include <clean-core/algorithm/sort.hh>
#include <clean-core/common/assert.hh>
#include <clean-core/common/profiling.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/check/resources.hh>
#include <shaped-graphics-language/check/structural_hash.hh>
#include <shaped-graphics-language/driver/impl/describe_binding.hh>
#include <shaped-graphics-language/driver/impl/front_end.hh>
#include <shaped-graphics-language/emit/impl/layout.hh>
#include <shaped-graphics-language/emit/impl/plan.hh>
#include <shaped-graphics-language/float_environment.hh>
#include <shaped-graphics-language/legalize/legalize.hh>

using namespace sgl;

namespace
{
namespace emit_impl = sgl::emit::impl;

/// How the host spells a type: as SGL does, but an instance of a generic struct as the target text names it,
/// `pair_float_int` for `pair[float, int]`, since a C++ struct is named by an identifier (CHK-339).
cc::string host_spelling(check::checked_module const& m, check::type_id type)
{
    auto const& t = m.at(type);
    if (t.kind != check::type_kind::structure || !check::is_valid(t.generic))
        return cc::string(m.name_of(type));
    return m.instance_identifier_of(type);
}

/// What kind of sampler `member` is to a layout: a static one says so by its settings, a bound one by its declaration.
cc::string_view sampler_type_of(check::checked_module const& m, check::member_info const& member)
{
    auto const& t = m.at(member.type);
    if (t.is_comparison)
        return "comparison";
    if (member.is_non_filtering)
        return "non_filtering";
    if (member.static_sampler >= 0)
    {
        auto const& state = m.samplers[member.static_sampler];
        if (state.min_filter == 0 && state.mag_filter == 0 && state.mip_filter == 0)
            return "non_filtering";
    }
    return "filtering";
}

/// A texture's `sg::texture_sample_type`, which the declaration states whole (the spec's bindings file, "Sample types").
cc::string_view sample_type_of(check::checked_module const& m, check::member_info const& member)
{
    auto const& t = m.at(member.type);
    if (t.is_depth)
        return "depth";
    auto const element = m.name_of(t.element);
    if (element.starts_with("uint"))
        return "uint";
    if (element.starts_with("int"))
        return "sint";
    return member.is_unfilterable || t.shape == check::texture_shape::d2_ms ? "unfilterable_float" : "filterable_float";
}

// An `sg::access_mode` name; SGL's own enum orders its members differently, so it is never cast across.
cc::string_view access_name(check::access_mode access)
{
    switch (access)
    {
    case check::access_mode::read:
        return "read";
    case check::access_mode::read_write:
        return "read_write";
    case check::access_mode::write:
        return "write";
    }
    return "read";
}

described_sampler describe_settings(check::sampler_state const& state)
{
    return {
        .min_filter = cc::string(check::k_sampler_filters[state.min_filter]),
        .mag_filter = cc::string(check::k_sampler_filters[state.mag_filter]),
        .mip_filter = cc::string(check::k_sampler_filters[state.mip_filter]),
        .address_u = cc::string(check::k_sampler_addresses[state.address_u]),
        .address_v = cc::string(check::k_sampler_addresses[state.address_v]),
        .address_w = cc::string(check::k_sampler_addresses[state.address_w]),
        .compare = state.compare >= 0 ? cc::string(check::k_compare_ops[state.compare]) : cc::string(),
        .max_anisotropy = state.max_anisotropy,
        .min_lod = state.min_lod,
        .max_lod = state.max_lod,
        .mip_lod_bias = state.mip_lod_bias,
    };
}

described_binding_member describe_resource(check::checked_module const& m,
                                           check::member_info const& member,
                                           i32 slot,
                                           cc::string host_name)
{
    auto const& t = m.at(member.type);
    auto result = described_binding_member{.name = member.name,
                                           .slot = slot,
                                           .host_name = cc::move(host_name),
                                           .access = cc::string("read")};
    switch (t.kind)
    {
    case check::type_kind::texture:
        result.kind = described_member_kind::texture;
        result.type = host_spelling(m, member.type);
        result.texture_dimension = cc::string(check::info_of(t.shape).sg_name);
        result.sample_type = cc::string(sample_type_of(m, member));
        break;
    case check::type_kind::image:
        result.kind = described_member_kind::image;
        result.type = host_spelling(m, member.type);
        result.texture_dimension = cc::string(check::info_of(t.shape).sg_name);
        result.image_format = cc::string(check::k_image_formats[t.format].name);
        result.access = cc::string(access_name(t.access));
        break;
    case check::type_kind::acceleration_structure:
        result.kind = described_member_kind::acceleration_structure;
        result.type = host_spelling(m, member.type);
        break;
    case check::type_kind::bytes:
        result.kind = described_member_kind::bytes;
        result.type = host_spelling(m, member.type);
        result.access = cc::string(t.is_mut ? "read_write" : "read");
        break;
    case check::type_kind::sampler:
        result.kind = described_member_kind::sampler;
        result.type = host_spelling(m, member.type);
        result.sampler_type = cc::string(sampler_type_of(m, member));
        if (member.static_sampler >= 0)
            result.static_sampler = describe_settings(m.samplers[member.static_sampler]);
        break;
    default:
        CC_UNREACHABLE("a resource kind the host has no description of");
    }
    return result;
}


/// EMIT-174: the column of a matrix, or the element of a one-dimensional array of builtins, and how many cross, as the
/// emitter declares them (`emit_impl::edge_pieces_of`).
cc::pair<cc::string, i32> pieces_of(check::checked_module const& m, check::type_id type)
{
    auto const pieces = emit_impl::edge_pieces_of(m, type);
    if (pieces.count == 0)
        return {};
    return {cc::string(m.name_of(pieces.piece)), pieces.count};
}

described_struct describe_struct(check::checked_module const& m, check::type_info const& t)
{
    auto result = described_struct{.name = m.at(t.symbol).name,
                                   .edge = t.edge,
                                   .shape = check::hex_of(check::structural_hash(m, m.at(t.members)))};
    auto location = 0;
    auto const semantics = t.edge == check::stage::vertex ? emit_impl::vertex_semantics(m, t) : cc::vector<cc::string>();
    auto index = isize(0);
    for (auto const& member : m.at(t.members))
    {
        auto [piece, pieces] = t.edge == check::stage::vertex ? pieces_of(m, member.type) : cc::pair<cc::string, i32>();
        // the position, the layer, the depth and the sample mask take no location
        auto const takes_location = !member.is_position && !member.is_layer && !member.is_viewport_index
                                 && !member.is_clip_distances && member.output == check::pixel_output::color;
        result.members.push_back({.name = member.name,
                                  .type = host_spelling(m, member.type),
                                  .location = takes_location ? location : -1,
                                  .stream = t.edge == check::stage::vertex ? emit_impl::stream_of(member) : cc::string(),
                                  .format = member.vertex_format,
                                  .output = member.output == check::pixel_output::sample_mask ? cc::string("sample_"
                                                                                                           "mask")
                                          : member.output != check::pixel_output::color       ? cc::string("depth")
                                                                                              : cc::string(),
                                  .semantic = t.edge == check::stage::vertex ? semantics[index++] : cc::string(),
                                  .is_per_instance = member.is_per_instance,
                                  .pieces = pieces,
                                  .piece = cc::move(piece)});
        if (takes_location)
            location += t.edge == check::stage::vertex ? emit_impl::edge_locations_of(m, member.type) : 1;
    }
    return result;
}

/// The name the host knows `id` by: bare for the prelude's and the source's own module's, `m.name` for another
/// module's (CHK-348).
cc::string host_name_of(check::checked_module const& m, check::symbol_id id)
{
    return m.qualified_name_of(id);
}

/// `driver::impl::host_type_name_of`, here by its short name.
cc::string host_type_name_of(check::checked_module const& m, check::type_id type)
{
    return driver::impl::host_type_name_of(m, type);
}

/// The module of `type`'s declaration where it is not the source's own; empty otherwise.
cc::string foreign_module_of_type(check::checked_module const& m, check::type_id type)
{
    auto const symbol = m.at(type).symbol;
    return check::is_valid(symbol) ? cc::string(m.foreign_module_of(symbol)) : cc::string();
}

/// The scalars of a value of `type` as its words hold them, each its path within the host value and its bytes; false
/// for a type some leaf of which no host holds so: a bool, a matrix, or a 3-vector an array pads.
bool variant_leaves(check::checked_module const& m,
                    check::type_id type,
                    cc::string const& path,
                    cc::vector<cc::pair<cc::string, i32>>& out)
{
    auto const& t = m.at(type);
    if (auto const* const record = m.builtin_type_of(type))
    {
        auto const bytes = check::scalar_bytes_of(record->leaf_kind);
        auto const size = bytes <= 2 ? 2 : 4;
        if (t.kind == check::type_kind::enumeration || bytes == 0 || bytes > 4
            || (record->leaf_count > 1 && !t.has_swizzles))
            return false;
        if (record->leaf_count == 1)
            out.push_back({path, size});
        else
            for (auto i = 0; i < record->leaf_count; ++i)
                out.push_back({cc::format("{}[{}]", path, i), size});
        return true;
    }
    if (m.is_plain_enum(type))
    {
        out.push_back({path, 4});
        return true;
    }
    if (t.kind == check::type_kind::array)
    {
        if (auto const* const element = m.builtin_type_of(t.element); element != nullptr && element->leaf_count == 3)
            return false;
        for (auto i = 0; i < t.count; ++i)
            if (!variant_leaves(m, t.element, cc::format("{}[{}]", path, i), out))
                return false;
        return t.count > 0;
    }
    if (t.kind != check::type_kind::structure || t.is_opaque || t.has_cases())
        return false;
    for (auto const& member : m.at(t.members))
        if (!variant_leaves(m, member.type, cc::format("{}.{}", path, member.name), out))
            return false;
    return true;
}

described_memory_struct describe_memory_struct(check::checked_module const& m,
                                               check::type_id type,
                                               emit_impl::address_space space)
{
    auto const placed = emit_impl::place_struct(m, type, space);
    auto result = described_memory_struct{.name = host_type_name_of(m, type),
                                          .module = foreign_module_of_type(m, type),
                                          .space = cc::string(emit_impl::is_storage(space) ? "storage" : "constants"),
                                          .size = placed.size};
    auto const members = m.at(m.at(type).members);
    for (auto i = isize(0); i < members.size(); ++i)
        if (members[i].type != check::checked_module::void_type)
            result.members.push_back(
                {.name = members[i].name,
                 // an enum is held as the int its case is, which is what the host writes
                 .type = m.is_plain_enum(members[i].type) ? cc::string("int") : host_type_name_of(m, members[i].type),
                 .offset = placed.offsets[i],
                 .size = placed.sizes[i]});
    // CHK-540: a struct with cases, as a host tests and builds a value of it
    auto const& t = m.at(type);
    auto const cases = m.at(t.struct_cases);
    for (auto const& c : cases)
    {
        auto writes = cc::vector<cc::pair<cc::string, cc::string>>();
        for (auto rest = cc::string_view(c.host_writes); !rest.empty();)
        {
            auto const end = rest.find(';');
            auto const one = end < 0 ? rest : rest.subview({.offset = 0, .size = end});
            rest = end < 0 ? cc::string_view() : rest.subview(end + 1);
            auto const equals = one.find('=');
            if (equals > 0)
                writes.push_back(
                    {cc::string(one.subview({.offset = 0, .size = equals})), cc::string(one.subview(equals + 1))});
        }
        result.cases.push_back({.name = c.name,
                                .parent = c.parent >= 0 ? cases[c.parent].name : cc::string(),
                                .leaf = c.leaf,
                                .condition = c.host_condition,
                                .is_buildable = c.leaf >= 0 && c.is_buildable,
                                .writes = cc::move(writes)});
    }
    for (auto const& v : m.at(t.variant_fields))
    {
        auto holders = cc::vector<cc::string>();
        for (auto const& c : cases)
            if (c.leaf >= 0 && (v.leaves & (u32(1) << c.leaf)) != 0)
                holders.push_back(c.name);
        auto leaves = cc::vector<cc::pair<cc::string, i32>>();
        if (m.builtin_type_of(v.type) == nullptr && !m.is_plain_enum(v.type) && !variant_leaves(m, v.type, {}, leaves))
            leaves.clear();
        result.variant_fields.push_back(
            {.name = v.name,
             .type = m.is_plain_enum(v.type) ? cc::string("int") : host_type_name_of(m, v.type),
             .offset = placed.offsets[t.first_word + v.word],
             .size = 4 * v.word_count,
             .cases = cc::move(holders),
             .declared_in = v.parent >= 0 ? cases[v.parent].name : cc::string(),
             .is_discriminant = v.is_discriminant,
             .leaves = cc::move(leaves)});
    }
    return result;
}

cc::vector<cc::string> feature_names(check::feature_set features)
{
    auto result = cc::vector<cc::string>();
    for (auto i = isize(0); i < check::k_feature_count; ++i)
        if (features.has(check::feature(i)))
            result.push_back(cc::string(check::k_feature_names[i]));
    return result;
}

/// The names a compile sets `options` by, which holds each once, in declaration order (CHK-354).
cc::vector<cc::string> option_names(check::checked_module const& m, cc::vector<check::symbol_id> options)
{
    cc::sort(options);
    auto result = cc::vector<cc::string>();
    for (auto const id : options)
        result.push_back(host_name_of(m, id));
    return result;
}

/// Adds the options the entry point of `function` reaches to `into`, each once.
void add_options_of(check::checked_module const& m, check::symbol_id function, cc::vector<check::symbol_id>& into)
{
    for (auto const& e : m.entry_points)
        if (e.function == function)
            for (auto const id : e.options)
            {
                auto is_known = false;
                for (auto const known : into)
                    is_known = is_known || known == id;
                if (!is_known)
                    into.push_back(id);
            }
}

/// An option the file sets, by the name it sets it by, spelled with the value the module was checked with.
described_option describe_option(check::checked_module const& m, check::symbol_id id)
{
    auto const& s = m.at(id);
    auto const& c = m.constants[s.info];
    // a float is spelled so a compile reads back the very value, with a point or an exponent as a literal has
    auto const real_text = [&]
    {
        auto text = m.name_of(c.type) == "float" ? cc::to_string(f32(c.real)) : cc::to_string(c.real);
        return text.contains('.') || text.contains('e') ? text : text + ".0";
    };
    auto value = c.kind == check::constant_kind::real ? real_text()
               : c.kind == check::constant_kind::integer
                   ? (c.is_unsigned ? cc::format("{}", u32(c.integer)) : cc::format("{}", c.integer))
               : m.name_of(c.type) == "bool" ? cc::string(m.at(m.at(c.type).cases)[c.case_index].name)
                                             : cc::format(".{}", m.at(m.at(c.type).cases)[c.case_index].name);
    auto follows = cc::vector<cc::string>();
    for (auto const option : c.computed_options)
        if (option != id)
            follows.push_back(host_name_of(m, option));
    return {.name = host_name_of(m, id),
            .type = cc::string(m.name_of(c.type)),
            .value = cc::move(value),
            .follows = cc::move(follows)};
}

/// `legal` is `e` legalized, which is the tree the footprint is read from; `float_floor` is the request's (CHK-435).
described_entry_point describe_entry_point(check::checked_module const& m,
                                           check::flat_entry_point const& e,
                                           check::flat_entry_point const& legal,
                                           check::float_level float_floor)
{
    auto result = described_entry_point{.name = e.name, .stage = e.entry_stage};
    for (auto axis = 0; axis < 3; ++axis)
        result.workgroup[axis] = e.workgroup[axis];
    result.is_dispatched_by_threads = e.is_auto_workgroup;
    result.preferred_subgroup_size = e.preferred_subgroup_size;
    result.float_guarantee = e.float_guarantee;
    if (u8(float_floor) > u8(e.float_guarantee))
    {
        result.float_guarantee = float_floor;
        result.is_float_raised_by_floor = true;
    }
    else if (check::is_valid(e.float_raised_by))
        result.float_raised_by = m.at(e.float_raised_by).name;
    for (auto const id : e.bindings)
        if (!m.bindings[m.at(id).info].is_workgroup)
            result.bindings.push_back(host_name_of(m, id));
    result.features = feature_names(e.features);
    result.options = option_names(m, e.options);
    result.footprint = check::footprint_of(m, legal);
    for (auto const id : driver::impl::file_samplers_of(m, legal))
        result.samplers.push_back(m.qualified_name_of(id));
    for (auto const t : m.callable_tables)
        for (auto const& x : legal.exprs)
            if (auto const* const base = x.node.try_as<check::flat_callable_base>(); base != nullptr && base->table == t)
            {
                result.callables_tables.push_back(m.qualified_name_of(t));
                break;
            }
    if (!e.traced_rays.empty())
        result.ray_set = m.qualified_name_of(e.traced_rays.front().set);
    auto facts = driver::impl::entry_interface_of(m, e);
    result.vertex_input = cc::move(facts.vertex_input);
    result.vertex_attributes = cc::move(facts.vertex_attributes);
    result.payload = cc::move(facts.payload);
    result.payload_shape = cc::move(facts.payload_shape);
    result.payload_size = facts.payload_size;
    result.attributes = cc::move(facts.attributes);
    result.attributes_shape = cc::move(facts.attributes_shape);
    result.attribute_size = facts.attribute_size;
    return result;
}

/// A binding as a frozen line names it: by its name and its shape.
cc::string bound_text(check::checked_module const& m, check::symbol_id b)
{
    return cc::format("{}@{}", host_name_of(m, b), check::hex_of(check::structural_hash(m, m.bindings[m.at(b).info])));
}

/// A binding list as a frozen line names it.
cc::string layout_text(check::checked_module const& m, ast::range_of<check::symbol_id> layout)
{
    auto result = cc::string();
    for (auto const b : m.at(layout))
        result += cc::format("{}{}", result.empty() ? "" : ", ", bound_text(m, b));
    return result;
}

/// The file samplers `is_reached` marks, parallel to `m.symbols`, each with its index among all the file's samplers
/// and its settings' shape, which a layout bakes.
cc::string baked_samplers(check::checked_module const& m, cc::span<u8 const> is_reached)
{
    auto result = cc::string();
    for (auto i = isize(0); i < m.file_samplers.size(); ++i)
    {
        auto const id = m.file_samplers[i];
        if (is_reached[index_of(id)] != 0)
            result += cc::format("{}{}#{}@{}", result.empty() ? "" : ", ", m.qualified_name_of(id), i,
                                 check::hex_of(check::structural_hash(m.samplers[m.at(id).info])));
    }
    return result;
}

/// Marks in `is_reached`, parallel to `m.symbols`, the file samplers of every entry point whose function is `entry`.
/// `legal` is parallel to `m.entry_points`.
void mark_samplers(check::checked_module const& m,
                   check::symbol_id entry,
                   cc::span<check::flat_entry_point const> legal,
                   cc::span<u8> is_reached)
{
    if (!check::is_valid(entry))
        return;
    for (auto i = isize(0); i < m.entry_points.size(); ++i)
        if (m.entry_points[i].function == entry)
            for (auto const id : driver::impl::file_samplers_of(m, legal[i]))
                is_reached[index_of(id)] = 1;
}

/// A list of names as a frozen line spells it, an empty one as `-`.
cc::string joined(cc::span<cc::string const> names)
{
    auto result = cc::string();
    for (auto const& name : names)
        result += cc::format("{}{}", result.empty() ? "" : ", ",
                             name.empty() ? cc::string_view("-") : cc::string_view(name));
    return result;
}

cc::string name_or_empty(check::checked_module const& m, check::symbol_id id)
{
    return check::is_valid(id) ? cc::string(m.at(id).name) : cc::string();
}

described_hit_group describe_hit_group(check::checked_module const& m, check::pipeline_info const& p)
{
    auto result = described_hit_group{.name = m.at(p.symbol).name,
                                      .ray_set = m.qualified_name_of(p.ray_set),
                                      .is_procedural = p.is_procedural,
                                      .intersection = name_or_empty(m, p.intersection)};
    auto const records = m.at(p.records);
    auto const rays = m.at(m.at(m.at(p.ray_set).type).members);
    for (auto i = isize(0); i < records.size(); i += 2)
    {
        result.closest_hits.push_back(name_or_empty(m, records[i]));
        result.any_hits.push_back(name_or_empty(m, records[i + 1]));
        result.traversals.push_back(p.is_procedural ? cc::format("sgl_{}_{}", m.at(p.symbol).name, rays[i / 2].name)
                                                    : cc::string());
    }
    return result;
}

/// `legal` holds each entry point of the module legalized, parallel to `m.entry_points`.
described_raytracing_pipeline describe_raytracing_pipeline(check::checked_module const& m,
                                                           check::pipeline_info const& p,
                                                           cc::span<check::flat_entry_point const> legal)
{
    auto result = described_raytracing_pipeline{
        .name = m.at(p.symbol).name,
        .ray_set = m.qualified_name_of(p.ray_set),
        .raygen = m.at(p.raygen).name,
        .has_host_hit_groups = p.has_host_hit_groups,
        .max_recursion_depth = p.max_recursion_depth,
        .inline_constants = check::is_valid(p.inline_constants) ? host_name_of(m, p.inline_constants) : cc::string()};
    auto features = m.functions[m.at(p.raygen).info].features;
    auto options = cc::vector<check::symbol_id>();
    add_options_of(m, p.raygen, options);
    for (auto const miss : m.at(p.misses))
    {
        result.misses.push_back(name_or_empty(m, miss));
        if (check::is_valid(miss))
        {
            features |= m.functions[m.at(miss).info].features;
            add_options_of(m, miss, options);
        }
    }
    for (auto const group : m.at(p.hit_groups))
    {
        auto const& g = m.pipelines[m.at(group).info];
        result.hit_groups.push_back(m.at(group).name);
        for (auto const entry : m.at(g.records))
            if (check::is_valid(entry))
            {
                features |= m.functions[m.at(entry).info].features;
                add_options_of(m, entry, options);
            }
        if (check::is_valid(g.intersection))
        {
            features |= m.functions[m.at(g.intersection).info].features;
            add_options_of(m, g.intersection, options);
        }
    }
    for (auto const& ray : m.at(m.at(m.at(p.ray_set).type).members))
        result.max_payload_size = cc::max(result.max_payload_size, m.ray_data_bytes(ray.type));
    // a triangle's barycentrics, and what each procedural group's intersection reports
    result.max_attribute_size = 8;
    for (auto const group : m.at(p.hit_groups))
        if (auto const& g = m.pipelines[m.at(group).info]; check::is_valid(g.intersection))
            result.max_attribute_size = cc::max(
                result.max_attribute_size, m.ray_data_bytes(m.at(m.functions[m.at(g.intersection).info].result).element));
    // a host's group may be procedural, and what it reports is compiled apart, so only the cap bounds it
    if (p.has_host_hit_groups)
        result.max_attribute_size = check::checked_module::max_attribute_bytes;
    for (auto const b : m.at(p.layout))
        result.layout.push_back(host_name_of(m, b));
    // CHK-562: every table of the program's callable section, in its order
    auto tables = cc::vector<check::pipeline_info const*>();
    for (auto const t : m.callable_tables)
        tables.push_back(&m.pipelines[m.at(t).info]);
    for (auto const* const t : tables)
    {
        for (auto const entry : m.at(t->records))
        {
            result.callables.push_back(m.qualified_name_of(entry));
            features |= m.functions[m.at(entry).info].features;
            add_options_of(m, entry, options);
        }
        result.has_host_callables = result.has_host_callables || t->has_host_callables;
        // CHK-343: only the section's last table takes the host's
        if (t->has_host_callables)
        {
            result.host_callable_parameter = host_type_name_of(m, t->callable_parameter);
            result.host_callable_shape = check::hex_of(check::structural_hash(m, t->callable_parameter));
        }
    }
    result.features = feature_names(features);
    result.options = option_names(m, cc::move(options));

    // One layout serves every shader, so it carries what any of them reaches, in index order.
    auto is_reached = cc::vector<u8>::create_filled(m.symbols.size(), 0);
    mark_samplers(m, p.raygen, legal, is_reached);
    for (auto const miss : m.at(p.misses))
        mark_samplers(m, miss, legal, is_reached);
    for (auto const group : m.at(p.hit_groups))
    {
        auto const& g = m.pipelines[m.at(group).info];
        for (auto const entry : m.at(g.records))
            mark_samplers(m, entry, legal, is_reached);
        mark_samplers(m, g.intersection, legal, is_reached);
    }
    for (auto const* const t : tables)
        for (auto const entry : m.at(t->records))
            mark_samplers(m, entry, legal, is_reached);
    for (auto const id : m.file_samplers)
        if (is_reached[index_of(id)] != 0)
            result.samplers.push_back(m.qualified_name_of(id));

    // The frozen part: what the generated definition fixes, so a reload that moves it cannot follow.
    auto rays = cc::string();
    auto const members = m.at(m.at(m.at(p.ray_set).type).members);
    for (auto const& ray : members)
        rays += cc::format("{}{} {}@{} {}", rays.empty() ? "" : ", ", ray.name, host_type_name_of(m, ray.type),
                           check::hex_of(check::structural_hash(m, ray.type)), m.ray_data_bytes(ray.type));
    result.frozen.push_back(cc::format("rays = {}: {}", result.ray_set, rays));
    result.frozen.push_back(cc::format("raygen = {}", result.raygen));
    result.frozen.push_back(cc::format("misses = {}", joined(result.misses)));
    auto groups = joined(result.hit_groups);
    if (p.has_host_hit_groups)
        groups += groups.empty() ? ".host" : ", .host";
    result.frozen.push_back(cc::format("hit groups = {}", groups));
    for (auto const group : m.at(p.hit_groups))
    {
        auto const& g = m.pipelines[m.at(group).info];
        auto const records = m.at(g.records);
        auto text = check::is_valid(g.intersection) ? cc::format("{}; ", m.at(g.intersection).name) : cc::string();
        for (auto i = isize(0); i < records.size(); i += 2)
            text += cc::format(
                "{}{}: {} + {}", i == 0 ? "" : ", ", members[i / 2].name,
                check::is_valid(records[i]) ? cc::string_view(m.at(records[i]).name) : cc::string_view("-"),
                check::is_valid(records[i + 1]) ? cc::string_view(m.at(records[i + 1]).name) : cc::string_view("-"));
        result.frozen.push_back(cc::format("hit group {} = {}", m.at(group).name, text));
    }
    auto callables = joined(result.callables);
    if (result.has_host_callables)
        callables += cc::format("{}.host {}@{}", callables.empty() ? "" : ", ", result.host_callable_parameter,
                                result.host_callable_shape);
    result.frozen.push_back(cc::format("callables = {}", callables));
    result.frozen.push_back(cc::format("max recursion depth = {}", result.max_recursion_depth));
    result.frozen.push_back(cc::format("max payload size = {}", result.max_payload_size));
    result.frozen.push_back(cc::format("max attribute size = {}", result.max_attribute_size));
    result.frozen.push_back(cc::format("layout = {}", layout_text(m, p.layout)));
    result.frozen.push_back(cc::format("inline constants = {}",
                                       check::is_valid(p.inline_constants) ? bound_text(m, p.inline_constants) : ""));
    result.frozen.push_back(cc::format("samplers = {}", baked_samplers(m, is_reached)));
    result.frozen.push_back(cc::format("features = {}", joined(result.features)));
    return result;
}

described_callables describe_callables(check::checked_module const& m, check::pipeline_info const& p)
{
    // CHK-348: a module's table and callables by the names the program gives them, `m.name`
    auto result = described_callables{.name = m.qualified_name_of(p.symbol),
                                      .parameter = host_type_name_of(m, p.callable_parameter),
                                      .parameter_shape = check::hex_of(check::structural_hash(m, p.callable_parameter)),
                                      .has_host = p.has_host_callables,
                                      .offset = m.callable_offset_of(p.symbol)};
    for (auto const entry : m.at(p.records))
        result.entries.push_back(m.qualified_name_of(entry));
    return result;
}

/// `legal` holds each entry point of the module legalized, parallel to `m.entry_points`.
described_pipeline describe_pipeline(check::checked_module const& m,
                                     check::pipeline_info const& p,
                                     cc::span<check::flat_entry_point const> legal)
{
    auto result = described_pipeline{.name = m.at(p.symbol).name};
    auto features = check::feature_set();
    auto options = cc::vector<check::symbol_id>();
    struct named_stage
    {
        check::symbol_id entry;
        cc::string* name;
    };
    // Parallel to `m.symbols`: whether a stage reaches it, a file-scope sampler being the only symbol that can.
    auto is_reached = cc::vector<u8>::create_filled(m.symbols.size(), 0);
    for (auto const s :
         {named_stage{p.vertex, &result.vertex}, named_stage{p.pixel, &result.pixel},
          named_stage{p.geometry, &result.geometry}, named_stage{p.tessellation_control, &result.tessellation_control},
          named_stage{p.tessellation_evaluation, &result.tessellation_evaluation}, named_stage{p.mesh, &result.mesh},
          named_stage{p.task, &result.task}})
        if (check::is_valid(s.entry))
        {
            *s.name = m.at(s.entry).name;
            features |= m.functions[m.at(s.entry).info].features;
            add_options_of(m, s.entry, options);
            mark_samplers(m, s.entry, legal, is_reached);
        }
    // what the geometry stage appends, from its stream parameter's kind
    if (check::is_valid(p.geometry))
        for (auto const& parameter : m.at(m.functions[m.at(p.geometry).info].parameters))
            if (m.at(parameter.type).kind == check::type_kind::stream && m.at(parameter.type).count > 0)
                result.geometry_corners = m.at(parameter.type).count;
    // One layout serves every stage, so it carries what any of them reaches, in index order.
    for (auto const id : m.file_samplers)
        if (is_reached[index_of(id)] != 0)
            result.samplers.push_back(m.qualified_name_of(id));
    for (auto const b : m.at(p.layout))
        result.layout.push_back(host_name_of(m, b));
    if (check::is_valid(p.inline_constants))
        result.inline_constants = host_name_of(m, p.inline_constants);
    // empty for a vertex stage that draws from no vertex buffer
    if (check::is_valid(p.vertex_input))
        result.vertex_input = host_type_name_of(m, p.vertex_input);
    if (check::is_valid(p.target_set))
    {
        result.target_set = host_type_name_of(m, p.target_set);
        for (auto const& member : m.at(m.at(p.target_set).members))
            if (member.output == check::pixel_output::color)
                result.targets.push_back(member.name);
    }
    result.features = feature_names(features);
    result.options = option_names(m, cc::move(options));

    auto const settings = m.at(p.settings);
    for (auto const& s : settings)
        result.settings.push_back({.path = s.path,
                                   .kind = s.kind,
                                   .integer = s.integer,
                                   .real = s.real,
                                   .enum_case = s.enum_case,
                                   .enum_name = s.enum_name});

    // The frozen part, which a reload compares line by line: a declaration by its name and its shape.
    auto const shaped = [&](check::type_id type)
    { return cc::format("{}@{}", host_type_name_of(m, type), check::hex_of(check::structural_hash(m, type))); };
    result.frozen.push_back(cc::format("layout = {}", layout_text(m, p.layout)));
    result.frozen.push_back(cc::format("inline constants = {}",
                                       check::is_valid(p.inline_constants) ? bound_text(m, p.inline_constants) : ""));
    result.frozen.push_back(
        cc::format("vertex input = {}", check::is_valid(p.vertex_input) ? shaped(p.vertex_input) : cc::string()));
    result.frozen.push_back(
        cc::format("target set = {}", check::is_valid(p.target_set) ? shaped(p.target_set) : cc::string()));
    // The samplers are baked into the layout too, each at its index among all the file's samplers.
    result.frozen.push_back(cc::format("samplers = {}", baked_samplers(m, is_reached)));
    // The host's code holds a shader per stage, so a reload that adds or drops one has nothing to build it with.
    auto stages = cc::string();
    for (auto const* name : {&result.vertex, &result.tessellation_control, &result.tessellation_evaluation,
                             &result.geometry, &result.task, &result.mesh, &result.pixel})
        if (!name->empty())
            stages += cc::format("{}{}", stages.empty() ? "" : ", ", *name);
    result.frozen.push_back(cc::format("stages = {}", stages));
    // A device lacking a feature a reload now needs would refuse the pipeline, so the build's needs are frozen too.
    auto needs = cc::string();
    for (auto const& name : result.features)
        needs += cc::format("{}{}", needs.empty() ? "" : ", ", name);
    result.frozen.push_back(cc::format("features = {}", needs));
    for (auto i = isize(0); i < settings.size(); ++i)
    {
        auto const& s = settings[i];
        auto const is_frozen
            = s.path.ends_with(".format") || s.path == "depth_stencil_format" || s.path == "sample_count";
        auto is_last = true;
        for (auto j = i + 1; j < settings.size(); ++j)
            is_last = is_last && settings[j].path != s.path;
        if (!is_frozen || !is_last)
            continue;
        auto const value = s.kind == check::setting_kind::host      ? cc::string(".host")
                         : s.kind == check::setting_kind::enum_case ? cc::format(".{}", s.enum_case)
                                                                    : cc::format("{}", s.integer);
        result.frozen.push_back(cc::format("{} = {}", s.path, value));
    }

    // Open is where the last word is `.host`: a later setting of that field takes it back.
    for (auto i = isize(0); i < settings.size(); ++i)
    {
        auto is_last = true;
        for (auto j = i + 1; j < settings.size(); ++j)
            is_last = is_last && settings[j].path != settings[i].path;
        if (is_last && settings[i].kind == check::setting_kind::host)
            result.open.push_back(settings[i].path);
    }
    return result;
}
} // namespace

sgl::described_binding sgl::driver::impl::describe_binding(check::checked_module const& m,
                                                           check::symbol const& s,
                                                           cc::string_view module)
{
    // CHK-171: the binding's name as the host knows it, a module's qualified by the module
    auto const host = module.empty() ? cc::string(s.name) : cc::format("{}.{}", module, s.name);
    auto const& b = m.bindings[s.info];
    auto const members = m.at(b.members);
    auto result = described_binding{.name = s.name,
                                    .is_inline = b.is_inline,
                                    .shape = check::hex_of(check::structural_hash(m, b))};

    if (b.is_inline)
    {
        auto const placed = sgl::emit::impl::place_block(m, members, sgl::emit::impl::block_space(b));
        for (auto i = isize(0); i < members.size(); ++i)
            result.members.push_back({.name = members[i].name,
                                      .kind = described_member_kind::constant,
                                      .type = host_type_name_of(m, members[i].type),
                                      .offset = placed.offsets[i],
                                      .size = placed.sizes[i]});
        result.block_size = placed.size;
        result.block_host_name = host;
        return result;
    }

    // Numbered as the emitter numbers them: the constant block first when there is one, then the resources in
    // declaration order, each the next slot of its group.
    auto const plain = sgl::emit::impl::plain_members_of(m, b);
    auto const placed = sgl::emit::impl::place_block(m, plain, sgl::emit::impl::block_space(b));
    if (!plain.empty())
    {
        result.block_size = placed.size;
        result.block_slot = 0;
        result.block_host_name = host;
    }
    auto const slots = sgl::emit::impl::member_slots(m, b);
    auto next_constant = isize(0);
    for (auto i = isize(0); i < members.size(); ++i)
    {
        auto const& whole = members[i];
        auto const slot = slots[i];
        // CHK-539: a block of its own, which holds the one value it names
        if (whole.is_constants_buffer)
        {
            auto const held = sgl::emit::impl::place_block(m, members.subspan({.offset = i, .size = 1}),
                                                           sgl::emit::impl::block_space(b));
            result.members.push_back({.name = whole.name,
                                      .kind = described_member_kind::constants_buffer,
                                      .type = host_type_name_of(m, whole.type),
                                      .size = held.size,
                                      .slot = slot,
                                      .host_name = cc::format("{}.{}", host, whole.name),
                                      .access = cc::string("read")});
            continue;
        }
        // a binding array is described as its element, taking one slot per element
        auto member = whole;
        auto count = 1;
        if (auto const& t = m.at(whole.type);
            t.kind == check::type_kind::array && check::is_resource(m.at(t.element).kind))
        {
            member.type = t.element;
            count = t.count;
        }
        auto const& t = m.at(member.type);
        if (t.kind == check::type_kind::buffer)
        {
            result.members.push_back(
                {.name = member.name,
                 .kind = described_member_kind::buffer,
                 .type = host_type_name_of(m, t.element),
                 .slot = slot,
                 .count = count,
                 .stride = sgl::emit::impl::element_stride(m, t.element, sgl::emit::impl::element_space(b, member)),
                 .host_name = cc::format("{}.{}", host, member.name),
                 .access = cc::string(t.is_mut ? "read_write" : "read")});
            continue;
        }
        if (check::is_resource(t.kind))
        {
            auto described = describe_resource(m, member, slot, cc::format("{}.{}", host, member.name));
            described.count = count;
            result.members.push_back(cc::move(described));
            continue;
        }
        result.members.push_back({.name = member.name,
                                  .kind = described_member_kind::constant,
                                  .type = host_type_name_of(m, member.type),
                                  .offset = placed.offsets[next_constant],
                                  .size = placed.sizes[next_constant]});
        ++next_constant;
    }
    return result;
}

sgl::described_file_sampler sgl::driver::impl::describe_file_sampler(check::checked_module const& m, check::symbol_id id)
{
    auto const& s = m.at(id);
    auto const& state = m.samplers[s.info];
    return {.name = m.qualified_name_of(id),
            .index = emit_impl::file_sampler_index(m, id),
            .sampler_type = cc::string(sampler_type_of(m, {.type = s.type, .static_sampler = s.info})),
            .settings = describe_settings(state),
            .shape = check::hex_of(check::structural_hash(state))};
}

cc::vector<sgl::check::symbol_id> sgl::driver::impl::file_samplers_of(check::checked_module const& m,
                                                                      check::flat_entry_point const& legal)
{
    // one pass over the code for the samplers it reaches, then those in their EMIT-133 order
    auto reached = cc::vector<check::symbol_id>();
    for (auto const& x : legal.exprs.values())
        if (auto const* const smp = x.node.try_as<check::flat_file_sampler>())
            if (!reached.contains(smp->sampler))
                reached.push_back(smp->sampler);
    auto result = cc::vector<check::symbol_id>();
    for (auto const id : m.file_samplers)
        if (reached.contains(id))
            result.push_back(id);
    return result;
}

cc::string sgl::driver::impl::host_type_name_of(check::checked_module const& m, check::type_id type)
{
    auto const& t = m.at(type);
    // an array of structs, `view.light[4]`: its element's host name, then its lengths as SGL writes them
    if (t.kind == check::type_kind::array)
    {
        auto base = type;
        while (m.at(base).kind == check::type_kind::array)
            base = m.at(base).element;
        auto const spelled = m.name_of(type);
        auto const bare = m.name_of(base);
        if (m.at(base).kind != check::type_kind::structure || !spelled.starts_with(bare))
            return cc::string(spelled);
        return host_type_name_of(m, base) + cc::string(spelled.subview(bare.size()));
    }
    if (t.kind != check::type_kind::structure || check::is_valid(t.tangent_of) || !check::is_valid(t.symbol))
        return host_spelling(m, type);
    // CHK-348: another module's struct as the program names it, an instance of a generic one by its template's module
    auto const module = m.foreign_module_of(t.symbol);
    return module.empty() ? host_spelling(m, type) : cc::format("{}.{}", module, host_spelling(m, type));
}

sgl::driver::impl::entry_interface sgl::driver::impl::entry_interface_of(check::checked_module const& m,
                                                                         check::flat_entry_point const& e)
{
    auto result = entry_interface();
    // CHK-88, CHK-89: a vertex entry point's stage struct is its vertex input, and one that takes none has none
    if (e.entry_stage == check::stage::vertex && check::is_valid(e.input))
    {
        result.vertex_input = host_type_name_of(m, e.input);
        // EMIT-268: its attributes as the input layout names them, read from the struct wherever it is declared, a
        // matrix or array member a piece each (EMIT-174)
        auto const& t = m.at(e.input);
        auto const semantics = emit_impl::vertex_semantics(m, t);
        auto location = 0;
        auto index = isize(0);
        for (auto const& member : m.at(t.members))
        {
            // the pieces and the locations as the emitter declares them, so the two never disagree
            auto const pieces = emit_impl::edge_pieces_of(m, member.type);
            for (auto i = 0; i < cc::max(pieces.count, 1); ++i)
                result.vertex_attributes.push_back(
                    {.name = member.name,
                     .type = pieces.count > 0 ? cc::string(m.name_of(pieces.piece)) : host_spelling(m, member.type),
                     .semantic = semantics[index],
                     .semantic_index = i,
                     .location = location + i * pieces.piece_locations,
                     .format = member.vertex_format,
                     .stream = emit_impl::stream_of(member),
                     .is_per_instance = member.is_per_instance});
            location += emit_impl::edge_locations_of(m, member.type);
            ++index;
        }
    }
    // CHK-328: a ray-tracing stage's payload is its one `mut` parameter, a callable's its parameter
    if (e.entry_stage >= check::stage::raygen && check::is_valid(e.input))
    {
        result.payload = host_type_name_of(m, e.input);
        result.payload_shape = check::hex_of(check::structural_hash(m, e.input));
        result.payload_size = m.ray_data_bytes(e.input);
    }
    // CHK-326, CHK-342: a hit takes a triangle's barycentrics or a procedural primitive's `A`, and an intersection
    // reports an `A`
    auto attributes = check::type_id::none;
    if (e.entry_stage == check::stage::intersection)
        attributes = m.at(m.functions[m.at(e.function).info].result).element;
    if (e.entry_stage == check::stage::closest_hit || e.entry_stage == check::stage::any_hit)
        for (auto const& parameter : m.at(m.functions[m.at(e.function).info].parameters))
        {
            if (parameter.is_mut)
                continue;
            auto const& t = m.at(parameter.type);
            auto const name = m.name_of(parameter.type);
            if (name == "triangle_hit" || name == "triangle_candidate")
                result.attribute_size = 8;
            else if (check::is_valid(t.generic) && check::is_valid(t.symbol)
                     && (m.at(t.symbol).name == "procedural_hit" || m.at(t.symbol).name == "procedural_candidate"))
                attributes = t.element;
        }
    if (check::is_valid(attributes))
    {
        result.attributes = host_type_name_of(m, attributes);
        result.attributes_shape = check::hex_of(check::structural_hash(m, attributes));
        result.attribute_size = m.ray_data_bytes(attributes);
    }
    return result;
}

cc::result<sgl::module_description, cc::string> sgl::describe(describe_request const& request)
{
    // EVAL-153: no host thread's float environment changes what a fold or a run computes
    sgl::ieee_float_scope const float_scope;
    CC_RECORD_SCOPE("sgl.describe");
    // A module is described through a program that joins it, which is its every file and nothing else.
    auto const is_module = !request.module.empty();
    auto const joining = cc::format("module {}\n", request.module);
    auto const program_name = cc::format("<module {}>", request.module);
    auto const front
        = is_module ? driver::impl::run_front_end(joining, program_name, request.library, request.options)
                    : driver::impl::run_front_end(request.source, request.source_name, request.library, request.options);
    // a description serves every entry point, so an error judged of any one of them fails it
    if (auto errors = front.errors_of(check::symbol_id::none); !errors.empty())
        return cc::error(cc::move(errors));

    auto const& m = front.module;
    // the options named within `span` of `file`, each once
    auto const options_within = [&](i32 file, source_span span)
    {
        auto options = cc::vector<check::symbol_id>();
        for (auto const& use : m.option_uses)
        {
            auto is_known = false;
            for (auto const known : options)
                is_known = is_known || known == use.option;
            if (use.file == file && use.where.offset >= span.offset && use.where.end() <= span.end() && !is_known)
                options.push_back(use.option);
        }
        return options;
    };
    // The options a binding's declaration names, which its layout and its formats then follow.
    // A member says which of them its own type names, so a host can take that format or that length at run time.
    auto const describe_options = [&](check::symbol const& s, described_binding& b)
    {
        auto const& ast = *front.asts[s.file];
        auto const& file = *front.files[s.file];
        auto const& decl = ast.at(s.declaration);
        b.options = option_names(m, options_within(s.file, file.at(decl.form).where));
        for (auto const member : ast.at(decl.node.as<ast::binding_decl>().members))
        {
            auto const* const f = ast.at(member).node.try_as<ast::field_decl>();
            if (f == nullptr)
                continue;
            auto const& field = ast.at(f->field);
            for (auto& described : b.members)
            {
                if (described.name != file.text_of(field.name))
                    continue;
                for (auto const option : options_within(s.file, file.at(field.form).where))
                {
                    auto const is_format = m.name_of(m.constants[m.at(option).info].type) == "pixel_format";
                    (is_format ? described.format_option : described.count_option) = host_name_of(m, option);
                }
            }
        }
    };
    if (is_module && m.reached_library_files.empty())
        return cc::error(
            cc::format("{}: error: no file of the library declares module {}\n", program_name, request.module));
    auto errors = cc::vector<emit::error>();
    auto result = module_description();
    auto described = cc::vector<check::symbol_id>();
    // the source's own declarations, or every file's of the module described, and none of a module either uses
    auto const is_own = [&](i32 file)
    {
        return is_module ? file >= m.prelude_file_count() && m.file_modules[file] == m.file_modules.back()
                         : file == front.program_file();
    };

    // Only the program's own declarations: the prelude describes nothing, and an imported module describes itself.
    for (auto i = isize(0); i < m.symbols.size(); ++i)
    {
        auto const id = check::symbol_id(i);
        auto const& s = m.at(id);
        // a module the program does not use is checked behind a layer of the whole library, and is nothing of its
        if (s.state != check::symbol_state::checked || !m.is_reached_file(s.file))
            continue;
        // an option of a module the source uses is the source's to set too, by its qualified name (CHK-354)
        auto const is_option = s.kind == check::symbol_kind::constant && m.constants[s.info].option == id;
        if (is_option && s.file >= m.prelude_file_count())
            result.options.push_back(describe_option(m, id));
        // a module's sampler shares the program's index space, so the host binds it too (EMIT-133)
        if (s.kind == check::symbol_kind::sampler && !is_own(s.file) && s.file >= m.prelude_file_count())
        {
            result.samplers.push_back(driver::impl::describe_file_sampler(m, id));
            continue;
        }
        if (!is_own(s.file) || is_option)
            continue;

        // workgroup memory has no host side, so the host is told nothing of it
        if (s.kind == check::symbol_kind::binding && m.bindings[s.info].is_workgroup)
            continue;
        if (s.kind == check::symbol_kind::binding)
        {
            auto const before = errors.size();
            emit_impl::validate_binding(m, id, errors);
            if (errors.size() == before)
            {
                // a module described is the host's module, whose own bindings it names as the program does
                result.bindings.push_back(
                    driver::impl::describe_binding(m, s, is_module ? request.module : m.foreign_module_of(id)));
                describe_options(s, result.bindings.back());
                described.push_back(id);
            }
        }
        else if (s.kind == check::symbol_kind::sampler)
            result.samplers.push_back(driver::impl::describe_file_sampler(m, id));
        else if (s.kind == check::symbol_kind::structure && check::is_valid(s.type))
        {
            auto const& t = m.at(s.type);
            if (t.edge == check::stage::none)
                continue;
            auto const role = t.edge == check::stage::vertex ? emit_impl::struct_role::vertex_input
                                                             : emit_impl::struct_role::render_targets;
            auto const before = errors.size();
            emit_impl::validate_edge_struct(m, s.type, role, errors);
            if (errors.size() == before)
                result.structs.push_back(describe_struct(m, t));
        }
    }
    cc::sort(cc::span<described_file_sampler>(result.samplers),
             [](described_file_sampler const& a, described_file_sampler const& b) { return a.index < b.index; });

    // The structs the described bindings place in memory, each once and after what it holds.
    // Once by type: two modules may each declare a struct of one name.
    auto placed = cc::vector<check::type_id>();
    for (auto const id : described)
    {
        for (auto const space : {emit_impl::address_space::constants, emit_impl::address_space::storage,
                                 emit_impl::address_space::packed_constants, emit_impl::address_space::packed_storage})
        {
            auto structs = cc::vector<check::type_id>();
            emit_impl::collect_placed_structs(m, id, space, structs);
            for (auto const type : structs)
            {
                auto is_known = false;
                for (auto const known : placed)
                    is_known = is_known || known == type;
                if (is_known)
                    continue;
                // EMIT-275: a struct a variant field holds has a host type too, which its accessor fills leaf by leaf
                auto const add_held = [&](auto const& self, check::type_id held) -> void
                {
                    while (m.at(held).kind == check::type_kind::array)
                        held = m.at(held).element;
                    if (m.at(held).kind != check::type_kind::structure || m.builtin_type_of(held) != nullptr
                        || m.at(held).has_cases() || !emit_impl::is_placeable(m, held))
                        return;
                    for (auto const known : placed)
                        if (known == held)
                            return;
                    for (auto const& member : m.at(m.at(held).members))
                        self(self, member.type);
                    placed.push_back(held);
                    result.memory_structs.push_back(describe_memory_struct(m, held, emit_impl::address_space::storage));
                };
                for (auto const& v : m.at(m.at(type).variant_fields))
                    add_held(add_held, v.type);
                placed.push_back(type);
                result.memory_structs.push_back(describe_memory_struct(m, type, space));
            }
        }
    }

    // What only an entry point can get wrong: its list, its signature and its body.
    auto legal = cc::vector<check::flat_entry_point>();
    for (auto const& e : m.entry_points)
    {
        auto const before = errors.size();
        legal.push_back(e.legalized != nullptr ? *e.legalized : check::legalize(m, e));
        // a compile writes a print or drops it (LEGAL-63), so no print keeps a description from being written
        emit_impl::validate(m, legal.back(), errors, true);
        if (errors.size() == before)
            result.entry_points.push_back(describe_entry_point(m, e, legal.back(), request.float_floor));
    }
    // CHK-403: an entry point that expects a diagnostic is never built, and says so rather than going missing
    if (!is_module)
        for (auto const& x : m.entry_expectations)
        {
            auto const& s = m.at(x.function);
            if (s.file != front.program_file()
                || result.unbuilt_entry_points.values().any([&](described_unbuilt_entry_point const& u)
                                                            { return u.name == s.name; }))
                continue;
            result.unbuilt_entry_points.push_back(
                {.name = cc::string(s.name), .stage = x.entry_stage, .why = "expects a diagnostic, so it is never built"});
        }

    for (auto const& p : m.pipelines)
    {
        if (is_module || m.at(p.symbol).file != front.program_file())
            continue;
        if (p.kind == check::pipeline_kind::hit_group)
            result.hit_groups.push_back(describe_hit_group(m, p));
        else if (p.kind == check::pipeline_kind::callables)
            continue;
        else if (p.kind == check::pipeline_kind::raytracing)
            result.raytracing_pipelines.push_back(describe_raytracing_pipeline(m, p, legal));
        else
            result.pipelines.push_back(describe_pipeline(m, p, legal));
    }
    // CHK-562: the program's whole callable section, its modules' tables too, so a host builds no index by hand
    if (!is_module)
        for (auto const t : m.callable_tables)
            result.callables.push_back(describe_callables(m, m.pipelines[m.at(t).info]));
    // every ray set of the program, a pipeline naming it or not, and every module's a pipeline or a hit group of the
    // program names, as `m.set` (CHK-329)
    auto named_sets = cc::vector<check::symbol_id>();
    for (auto const& p : m.pipelines)
        if (!is_module && m.at(p.symbol).file == front.program_file() && check::is_valid(p.ray_set))
            named_sets.push_back(p.ray_set);
    for (auto i = isize(0); i < m.symbols.size(); ++i)
    {
        auto const& s = m.symbols[i];
        auto const is_named = named_sets.values().any([&](check::symbol_id n) { return n == check::symbol_id(i); });
        if (s.kind == check::symbol_kind::structure && !is_module && (s.file == front.program_file() || is_named)
            && s.state == check::symbol_state::checked && ast::is_valid(s.declaration))
        {
            auto const* const d = front.asts[s.file]->at(s.declaration).node.try_as<ast::struct_decl>();
            if (d == nullptr || !d->is_ray_set)
                continue;
            auto set = described_ray_set{.name = m.qualified_name_of(check::symbol_id(i))};
            for (auto const& ray : m.at(m.at(s.type).members))
            {
                set.rays.push_back(ray.name);
                set.payloads.push_back(host_type_name_of(m, ray.type));
                set.payload_sizes.push_back(m.ray_data_bytes(ray.type));
                set.payload_shapes.push_back(check::hex_of(check::structural_hash(m, ray.type)));
            }
            result.ray_sets.push_back(cc::move(set));
        }
    }

    if (!errors.empty())
    {
        // A binding is judged on its own and again under every entry point that lists it, so its errors are said once.
        auto text = cc::string();
        for (auto i = isize(0); i < errors.size(); ++i)
        {
            auto const& error = errors[i];
            auto is_repeat = false;
            for (auto j = isize(0); j < i; ++j)
                is_repeat = is_repeat || errors[j] == error;
            if (!is_repeat)
                text.appendf("{}: error: {}: {}\n", is_module ? cc::string_view(program_name) : request.source_name,
                             emit::to_string(error.kind), error.detail);
        }
        return cc::error(cc::move(text));
    }
    return result;
}

#include <clean-core/common/utility.hh>
#include <clean-core/string/format.hh>
#include <shaped-graphics-language/check/impl/checker.hh>
#include <shaped-graphics-language/check/resources.hh>

using namespace sgl;
using namespace sgl::check;
using namespace sgl::check::impl;

namespace
{
/// The stage the one entry attribute a function carries makes it, or `none`.
stage stage_of(bool is_vertex,
               bool is_pixel,
               bool is_compute,
               bool is_geometry,
               bool is_control,
               bool is_evaluation,
               bool is_mesh,
               bool is_task)
{
    if (is_task)
        return stage::task;
    if (is_mesh)
        return stage::mesh;
    if (is_vertex)
        return stage::vertex;
    if (is_pixel)
        return stage::pixel;
    if (is_geometry)
        return stage::geometry;
    if (is_control)
        return stage::tessellation_control;
    if (is_evaluation)
        return stage::tessellation_evaluation;
    return is_compute ? stage::compute : stage::none;
}
} // namespace

/// True for the prelude's `int3`, which is what a dispatch reports a thread's id as.
bool checker::is_int3(type_id type) const
{
    auto const* const record = out.builtin_type_of(type);
    return record != nullptr && record->name == "int3";
}

/// `@stages(.pixel)` or `@stages(.vertex, .pixel)`: a bad argument reports and leaves every stage.
sgl::u16 checker::stages_of(i32 file, ast::attribute const* a)
{
    if (a == nullptr)
        return k_every_stage;

    // CHK-208: each argument is one stage as an enum case; the function is reached only from an entry point of one.
    auto result = u16(0);
    auto const arguments = ast_of(file).at(a->arguments);
    for (auto const& argument : arguments)
    {
        auto const* const dot
            = ast::is_valid(argument.value) ? ast_of(file).at(argument.value).node.try_as<ast::leading_dot>() : nullptr;
        auto const name = dot != nullptr ? text_of(file, dot->name) : cc::string_view();
        auto s = stage::none;
        for (auto i = u8(stage::vertex); i <= u8(stage::callable); ++i)
            if (name == stage_name(stage(i)))
                s = stage(i);
        if (!argument.name.empty() || argument.is_splat || s == stage::none)
        {
            report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
                   "@stages takes the stages a function may be reached from: `@stages(.pixel)`, `@stages(.vertex, "
                   ".pixel)`");
            return k_every_stage;
        }
        result = u16(result | stage_bit(s));
    }
    if (arguments.empty())
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name, "@stages names at least one stage");
        return k_every_stage;
    }
    return result;
}

pixel_output checker::pixel_output_of(i32 file,
                                      ast::range_of<ast::attribute> attributes,
                                      type_id member_type,
                                      cc::string_view name)
{
    auto const* const depth = find_attribute(file, attributes, "depth");
    auto const* const mask = find_attribute(file, attributes, "sample_mask");
    if (depth == nullptr && mask == nullptr)
        return pixel_output::color;
    // CHK-276: the pixel's depth is a float and its sample mask a uint, and a member is one of them at most
    if (depth != nullptr && mask != nullptr)
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, depth->name,
               cc::format("{} is the depth or the sample mask, not both", name));
        return pixel_output::depth;
    }
    if (mask != nullptr)
    {
        if (out.name_of(member_type) != "uint")
            report(diagnostic_kind::type_mismatch, file, mask->name,
                   cc::format("a @sample_mask member is a uint, and {} is a {}", name, out.name_of(member_type)));
        return pixel_output::sample_mask;
    }
    if (out.name_of(member_type) != "float")
        report(diagnostic_kind::type_mismatch, file, depth->name,
               cc::format("a @depth member is a float, and {} is a {}", name, out.name_of(member_type)));
    auto const arguments = ast_of(file).at(depth->arguments);
    if (arguments.empty())
        return pixel_output::depth;
    auto const* const dot = arguments.size() == 1 && ast::is_valid(arguments[0].value) && arguments[0].name.empty()
                              ? ast_of(file).at(arguments[0].value).node.try_as<ast::leading_dot>()
                              : nullptr;
    auto const promise = dot != nullptr ? text_of(file, dot->name) : cc::string_view();
    if (promise == "greater_equal")
        return pixel_output::depth_greater_equal;
    if (promise == "less_equal")
        return pixel_output::depth_less_equal;
    report(diagnostic_kind::invalid_attribute_arguments, file, depth->name,
           "@depth takes nothing, or the direction it only moves in: `@depth(.greater_equal)`, `@depth(.less_equal)`");
    return pixel_output::depth;
}

cc::string checker::vertex_format_of(i32 file, ast::attribute const* a, type_id member_type)
{
    if (a == nullptr)
        return {};

    // What each `sg::vertex_attribute_format` decodes into, so a format and the member reading it agree.
    struct decoded
    {
        cc::string_view format;
        cc::string_view type;
    };
    static constexpr decoded k_formats[] = {
        {"f32", "float"},   {"vec2f", "float2"}, {"vec3f", "float3"},       {"vec4f", "float4"},     {"i32", "int"},
        {"vec2i", "int2"},  {"vec3i", "int3"},   {"vec4i", "int4"},         {"u32", "uint"},         {"vec2u", "uint2"},
        {"vec3u", "uint3"}, {"vec4u", "uint4"},  {"rgba8_unorm", "float4"}, {"rgba8_uint", "uint4"},
    };

    auto const arguments = ast_of(file).at(a->arguments);
    auto const* const dot = arguments.size() == 1 && ast::is_valid(arguments[0].value) && arguments[0].name.empty()
                              ? ast_of(file).at(arguments[0].value).node.try_as<ast::leading_dot>()
                              : nullptr;
    auto const name = dot != nullptr ? text_of(file, dot->name) : cc::string_view();
    for (auto const& f : k_formats)
    {
        if (f.format != name)
            continue;
        // an array's elements are read an attribute apiece (CHK-422), so the format states each one's
        auto const* const t = member_type == checked_module::error_type || out.builtin_type_of(member_type) != nullptr
                                ? nullptr
                                : &out.at(member_type);
        auto const read = t != nullptr && t->kind == type_kind::array && t->count > 0 ? t->element : member_type;
        if (out.name_of(read) != f.type)
            report(diagnostic_kind::type_mismatch, file, a->name,
                   cc::format("@format(.{}) decodes into a {}, and the member is a {}", name, f.type,
                              out.name_of(member_type)));
        return cc::string(name);
    }
    report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
           "@format on a vertex member takes one case of sg::vertex_attribute_format: `@format(.rgba8_unorm)`");
    return {};
}

/// `@interpolate(.flat)` or `@interpolate(.linear, .centroid)`; a bad argument reports and leaves the default.
interpolation checker::interpolation_of(i32 file, ast::attribute const* a)
{
    auto result = interpolation();
    if (a == nullptr)
        return result;

    // CHK-273: a kind, then a sampling that only a kind other than flat takes
    auto const arguments = ast_of(file).at(a->arguments);
    auto const case_at = [&](isize i)
    {
        auto const& argument = arguments[i];
        auto const* const dot
            = ast::is_valid(argument.value) ? ast_of(file).at(argument.value).node.try_as<ast::leading_dot>() : nullptr;
        return dot != nullptr && argument.name.empty() && !argument.is_splat ? text_of(file, dot->name)
                                                                             : cc::string_view();
    };
    auto const kind = arguments.size() >= 1 ? case_at(0) : cc::string_view();
    auto const sampling = arguments.size() >= 2 ? case_at(1) : cc::string_view("center");
    auto const is_kind = kind == "perspective" || kind == "linear" || kind == "flat";
    auto const is_sampling = sampling == "center" || sampling == "centroid" || sampling == "sample";
    if (arguments.empty() || arguments.size() > 2 || !is_kind || !is_sampling
        || (kind == "flat" && arguments.size() == 2))
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "@interpolate takes a kind - `.perspective`, `.linear` or `.flat` - and, for the first two, a sampling: "
               "`.center`, `.centroid` or `.sample`");
        return result;
    }
    result.kind = kind == "linear" ? interpolation::kind_t::linear
                : kind == "flat"   ? interpolation::kind_t::flat
                                   : interpolation::kind_t::perspective;
    result.sampling = sampling == "centroid" ? interpolation::sampling_t::centroid
                    : sampling == "sample"   ? interpolation::sampling_t::sample
                                             : interpolation::sampling_t::center;
    return result;
}

/// `@compute(64)` or `@compute(8, 8, 1)`: the axes nobody wrote are 1, and a bad argument reports and stays 1.
cc::fixed_array<sgl::i32, 3> checker::workgroup_of(i32 file, ast::attribute const* a)
{
    auto result = cc::fixed_array<i32, 3>{1, 1, 1};
    if (a == nullptr)
        return result;

    auto const arguments = ast_of(file).at(a->arguments);
    if (arguments.empty() || arguments.size() > 3)
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "@compute takes one to three workgroup sizes: `@compute(64)`, `@compute(8, 8)`");
        return result;
    }
    for (auto i = isize(0); i < arguments.size(); ++i)
    {
        auto const& argument = arguments[i];
        // CHK-370: an int literal, or the name of an int const
        auto const value = ast::is_valid(argument.value) && !argument.is_splat ? constant_count(file, argument.value)
                                                                               : cc::optional<i32>();
        if (!argument.name.empty() || argument.is_splat || !value.has_value() || value.value() < 1)
        {
            report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
                   "a workgroup size is a positive int literal, or the name of a positive int const");
            return {1, 1, 1};
        }
        result[i] = value.value();
    }
    return result;
}

/// `@preferred_subgroup_size(64)`: a power of two from 4 to 128, on a compute entry point alone.
sgl::i32 checker::preferred_subgroup_size_of(i32 file, ast::attribute const* a, bool is_compute)
{
    if (a == nullptr)
        return 0;
    auto const arguments = ast_of(file).at(a->arguments);
    // CHK-371: an int literal, or the name of an int const
    auto const value = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                            && ast::is_valid(arguments[0].value)
                         ? constant_count(file, arguments[0].value)
                         : cc::optional<i32>();
    auto const n = value.has_value() ? value.value() : 0;
    if (!is_compute)
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "@preferred_subgroup_size asks for the subgroups of a compute entry point, and stands on one alone");
    else if (n < 4 || n > 128 || (n & (n - 1)) != 0)
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "a preferred subgroup size is a power of two from 4 to 128, written as an int literal or the name of "
               "an int const");
    else
        return n;
    return 0;
}

/// CHK-571: `@clip_distances` takes no argument.
bool checker::clip_distances_of(i32 file, ast::attribute const* a)
{
    if (a == nullptr)
        return false;
    if (!ast_of(file).at(a->arguments).empty() || sgl::is_valid(a->list))
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "@clip_distances takes no argument: the field's type says how many distances it holds");
    return true;
}

void checker::judge_clip_distances(type_id link,
                                   cc::string_view what,
                                   bool is_vertex,
                                   cc::function_ref<void(cc::string_view)> invalid)
{
    if (!is_valid(link) || link == checked_module::error_type || out.at(link).kind != type_kind::structure)
        return;
    // one field of clip distances at most, a float[N] of 1 to 8, which every target allows
    auto clips = 0;
    for (auto const& m : out.at(out.at(link).members))
        if (m.is_clip_distances)
        {
            ++clips;
            auto const& held = out.at(m.type);
            auto const is_floats = m.type != checked_module::error_type && held.kind == type_kind::array
                                && held.count >= 1 && held.count <= 8 && out.name_of(held.element) == "float";
            if (m.type != checked_module::error_type && !is_floats)
                invalid(cc::format("the @clip_distances field '{}' is a float[N] with N from 1 to 8", m.name));
            // the rasterizer reads them, as it does the position; a stage after the vertex stage refuses @per_draw on
            // every member already (CHK-393)
            if (m.has_interpolate || (m.is_per_draw && is_vertex))
                invalid(cc::format("the @clip_distances member '{}' is the rasterizer's, and takes no @interpolate "
                                   "and no @per_draw",
                                   m.name));
        }
    if (clips > 1)
        invalid(cc::format("{} a struct with at most one @clip_distances field", what));
}

/// CHK-564, CHK-565: `@early_depth_test` on a pixel entry point, with no argument, whose result has no `@depth` or
/// `@sample_mask` member.
bool checker::early_depth_test_of(i32 file, ast::attribute const* a, bool is_pixel, type_id result)
{
    if (a == nullptr)
        return false;
    if (!is_pixel || !ast_of(file).at(a->arguments).empty() || sgl::is_valid(a->list))
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "@early_depth_test takes no argument, and stands on a @pixel entry point alone");
        return false;
    }
    if (is_valid(result) && result != checked_module::error_type && out.at(result).kind == type_kind::structure)
        for (auto const& m : out.at(out.at(result).members))
            if (m.output != pixel_output::color)
            {
                report(diagnostic_kind::invalid_entry_point, file, a->name,
                       cc::format("@early_depth_test decides the depth and stencil tests before the stage runs, so "
                                  "its result has no {} member, which it would decide after them; {} is one",
                                  m.output == pixel_output::sample_mask ? "@sample_mask" : "@depth", m.name));
                return false;
            }
    return true;
}

/// CHK-369: `@padding(.none)`, where GPU memory leaves no room but what C++ leaves.
sgl::check::padding_kind checker::padding_of(i32 file, ast::attribute const* a)
{
    if (a == nullptr)
        return padding_kind::natural;
    auto const arguments = ast_of(file).at(a->arguments);
    auto const* const dot = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                                 && ast::is_valid(arguments[0].value)
                              ? ast_of(file).at(arguments[0].value).node.try_as<ast::leading_dot>()
                              : nullptr;
    auto const rule = dot != nullptr ? text_of(file, dot->name) : cc::string_view();
    if (rule == "none")
        return padding_kind::none;
    // CHK-532: the default, stated where a host would expect another layout
    if (rule == "natural")
        return padding_kind::natural;
    if (rule == "every_element")
        return padding_kind::every_element;
    if (rule == "every_column")
        unsupported(file, a->name, "@padding(.every_column), since a mat3's columns stand 16 bytes apart already");
    else
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               "@padding takes where GPU memory leaves room: `@padding(.natural)`, `@padding(.none)` or "
               "`@padding(.every_element)`");
    return padding_kind::natural;
}

/// CHK-435: `@float(.precise)`, the least float guarantee a function's body needs.
sgl::check::float_level checker::float_level_of(i32 file, ast::attribute const* a)
{
    if (a == nullptr)
        return float_level::fast;
    auto const arguments = ast_of(file).at(a->arguments);
    auto const* const dot = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                                 && ast::is_valid(arguments[0].value)
                              ? ast_of(file).at(arguments[0].value).node.try_as<ast::leading_dot>()
                              : nullptr;
    auto const level = dot != nullptr ? text_of(file, dot->name) : cc::string_view();
    if (level == "fast")
        return float_level::fast;
    if (level == "specials")
        return float_level::specials;
    if (level == "precise")
        return float_level::precise;
    if (level == "ieee")
        return float_level::ieee;
    report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
           "@float takes the guarantee a body needs: `.fast`, `.specials`, `.precise` or `.ieee`");
    return float_level::fast;
}

/// `@stream(normals)`: one bare name, which is the buffer a vertex input member is read from.
cc::string checker::name_argument_of(i32 file, ast::attribute const* a)
{
    if (a == nullptr)
        return {};
    auto const arguments = ast_of(file).at(a->arguments);
    auto const* const name = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                                  && ast::is_valid(arguments[0].value)
                               ? ast_of(file).at(arguments[0].value).node.try_as<ast::name>()
                               : nullptr;
    if (name == nullptr)
    {
        auto const attribute = text_of(file, a->name);
        report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
               cc::format("@{} takes one name: `@{}({})`", attribute, attribute,
                          attribute == "sampler" ? "linear" : "normals"));
        return {};
    }
    return cc::string(text_of(file, name->where));
}

// ---- types ----------------------------------------------------------------------------------------------------------

bool checker::is_named(i32 file, ast::expr_id expr, cc::string_view name) const
{
    if (!ast::is_valid(expr))
        return false;
    auto const* const n = ast_of(file).at(expr).node.try_as<ast::name>();
    return n != nullptr && text_of(file, n->where) == name;
}

type_id checker::buffer_type(type_id element, bool is_mut)
{
    // Interned, because type equality is id equality: two mentions of `buffer[float]` are one type.
    auto spelled = cc::format("{}buffer[{}]", is_mut ? "mut " : "", out.name_of(element));
    auto& alike = interned_types[spelled];
    for (auto const id : alike)
    {
        auto const& t = out.at(id);
        if (t.kind == type_kind::buffer && t.element == element && t.is_mut == is_mut)
            return id;
    }
    auto const id = type_id(out.types.size());
    out.types.push_back({.kind = type_kind::buffer, .element = element, .is_mut = is_mut, .spelled = cc::move(spelled)});
    alike.push_back(id);
    return id;
}

type_id checker::resolve_buffer(i32 file, ast::expr_id expr, ast::index const& node, function_scope const* scope)
{
    auto const where = span_of(file, expr);
    auto const arguments = ast_of(file).at(node.arguments);
    if (arguments.size() != 1 || !arguments[0].name.empty() || arguments[0].is_splat)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, where, "a buffer takes one element type: `buffer[float]`");
        return checked_module::error_type;
    }

    auto const element = resolve_type(file, arguments[0].value, scope);
    if (element == checked_module::error_type)
        return checked_module::error_type;

    // Whether the element can stand in memory is the emitter's to judge, as it is for a block's members.
    return buffer_type(element, false);
}

bool checker::is_constants_buffer_type(i32 file, ast::expr_id expr) const
{
    if (!ast::is_valid(expr))
        return false;
    auto const& e = ast_of(file).at(expr);
    if (auto const* const q = e.node.try_as<ast::qualified_type>())
        return is_constants_buffer_type(file, q->type);
    auto const* const applied = e.node.try_as<ast::index>();
    return applied != nullptr && is_named(file, applied->object, "constants");
}

type_id checker::resolve_constants_buffer(i32 file, ast::expr_id expr, bool is_workgroup)
{
    auto const where = span_of(file, expr);
    auto const& e = ast_of(file).at(expr);
    if (e.node.is<ast::qualified_type>())
    {
        report(diagnostic_kind::wrong_kind_of_name, file, where,
               "a constant buffer is only read, so `constants[T]` is never `mut` or `out`");
        return checked_module::error_type;
    }
    if (is_workgroup)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, where,
               "a @workgroup binding holds values the workgroup shares, and `constants[T]` is a constant buffer the "
               "host binds");
        return checked_module::error_type;
    }
    auto const arguments = ast_of(file).at(e.node.as<ast::index>().arguments);
    if (arguments.size() != 1 || !arguments[0].name.empty() || arguments[0].is_splat)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, where,
               "a constant buffer holds one struct: `constants[view_params]`");
        return checked_module::error_type;
    }
    auto const held = resolve_type(file, arguments[0].value);
    if (held == checked_module::error_type)
        return held;
    auto const& t = out.at(held);
    if (out.builtin_type_of(held) != nullptr || t.kind != type_kind::structure || t.is_opaque)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, arguments[0].value),
               cc::format("a constant buffer holds a struct the host lays out, and {} is none; a plain member holds "
                          "any other value",
                          out.name_of(held)));
        return checked_module::error_type;
    }
    set_type(file, expr, held);
    return held;
}

type_id checker::resolve_type(i32 file, ast::expr_id expr, function_scope const* scope)
{
    if (!ast::is_valid(expr))
        return checked_module::error_type;

    auto const& e = ast_of(file).at(expr);
    auto const where = span_of(file, expr);
    auto result = checked_module::error_type;
    // CHK-317: a function type is a parameter's whole type, so no type inside this one may be one
    auto const is_whole_parameter_type = allows_function_type;
    allows_function_type = false;

    auto const allows_attributes = allows_type_attributes;
    allows_type_attributes = false;
    if (!e.attributes.empty() && !allows_attributes)
        unsupported(file, where, "an attribute on a type");

    // CHK-541: `material.glass` names cases of a struct, which only a position that keeps them may stand for
    if (e.node.is<ast::member>() || e.node.is<ast::call>())
    {
        auto* const keeps = accepts_cases;
        accepts_cases = nullptr;
        auto view_type = type_id::none;
        auto view = u32(0);
        if (resolve_case_view(file, expr, view_type, view))
        {
            if (keeps != nullptr)
                *keeps = view;
            else if (view_type != checked_module::error_type)
                unsupported(file, where,
                            "a case of a struct as this type; a parameter, a result, a `let` and `as` take one");
            set_type(file, expr, view_type);
            return view_type;
        }
    }
    accepts_cases = nullptr;

    auto const* const n = e.node.try_as<ast::name>();
    auto const resource = n != nullptr ? resolve_resource_name(file, expr, text_of(file, n->where)) : type_id::none;
    // CHK-338: a type parameter in scope hides every type of its name
    auto parameter = type_id::none;
    for (auto i = type_parameter_names.size(); n != nullptr && i > 0 && !is_valid(parameter); --i)
        if (type_parameter_names[i - 1].first == text_of(file, n->where))
            parameter = type_parameter_names[i - 1].second;
    // a value parameter, or the constant it stands for in an instance, names a value and no type
    if (is_valid(parameter) && (out.at(parameter).kind == type_kind::constant || is_valid(out.at(parameter).element)))
    {
        report(diagnostic_kind::wrong_kind_of_name, file, where,
               cc::format("{} is a value parameter, which names a value and no type", text_of(file, n->where)));
        result = checked_module::error_type;
    }
    else if (is_valid(parameter))
        result = parameter;
    else if (e.node.is<ast::void_ref>())
        result = checked_module::void_type;
    else if (resource != type_id::none)
        result = resource;
    else if (n != nullptr
             || (e.node.is<ast::member>() && module_named(file, e.node.as<ast::member>().object, scope) >= 0))
    {
        // CHK-348: `m.name` names a type of module `m` as `name` names one of the file's
        auto const text = text_of(file, where);
        auto const* const found = symbols_named(file, expr, nullptr);
        // CHK-54: types and values share one namespace, so a local hides a type of its name
        if (auto const* const local = scope != nullptr && n != nullptr ? scope->find_local(text) : nullptr)
        {
            set_target(file, expr, local->where);
            report(diagnostic_kind::wrong_kind_of_name, file, where,
                   cc::format("{} is a local, and a type stands here", text));
        }
        else if (found == nullptr && n != nullptr && used_module(file, text) >= 0)
            report(diagnostic_kind::wrong_kind_of_name, file, where,
                   cc::format("{} is a module, and only `{}.name` names a type of it", text, text));
        else if (found == nullptr)
            report(diagnostic_kind::unknown_name, file, where, text);
        else
        {
            auto const id = found->front();
            auto const kind = out.at(id).kind;
            set_target(file, expr, {.kind = target_kind::symbol, .symbol = id});
            if (kind == symbol_kind::structure || kind == symbol_kind::enumeration)
            {
                if (demand(id, file, where) == symbol_state::checked)
                    result = out.at(id).type;
            }
            else if (kind == symbol_kind::alias)
            {
                // CHK-14: the type it names; a function type stands where a parameter's whole type does alone (CHK-317)
                if (demand(id, file, where) == symbol_state::checked)
                    result = out.at(id).type;
                if (result != checked_module::error_type && out.at(result).kind == type_kind::function
                    && !is_whole_parameter_type)
                {
                    report(diagnostic_kind::wrong_kind_of_name, file, where,
                           cc::format("{} names a function type, which is the type of a parameter, and of nothing else",
                                      text));
                    result = checked_module::error_type;
                }
            }
            else
                report(diagnostic_kind::wrong_kind_of_name, file, where,
                       cc::format("{} is a {}, and a type stands here", text,
                                  kind == symbol_kind::function   ? "function"
                                  : kind == symbol_kind::constant ? "const"
                                  : kind == symbol_kind::sampler  ? "sampler"
                                                                  : "binding"));
        }
    }
    else if (auto const* const applied = e.node.try_as<ast::index>())
    {
        if (is_named(file, applied->object, "buffer"))
            result = resolve_buffer(file, expr, *applied, scope);
        else if (is_named(file, applied->object, "atomic"))
            result = resolve_atomic(file, expr, *applied, scope);
        else if (is_named(file, applied->object, "scalar_of"))
        {
            // CHK-423: the scalar of a vector or a matrix type, open while its type is
            auto const arguments = ast_of(file).at(applied->arguments);
            if (arguments.size() != 1 || !arguments[0].name.empty() || arguments[0].is_splat)
                report(diagnostic_kind::wrong_kind_of_name, file, where, "scalar_of takes one type: `scalar_of[float3]`");
            else if (auto const of = resolve_value_type(file, arguments[0].value, scope); of != checked_module::error_type)
            {
                result = scalar_of_type(of);
                if (result == checked_module::error_type)
                    report(diagnostic_kind::wrong_kind_of_name, file, where,
                           cc::format("{} is no vector or matrix, so it has no scalar_of", out.name_of(of)));
            }
        }
        else if (is_named(file, applied->object, "tangent"))
            result = resolve_tangent(file, expr, *applied, scope);
        // CHK-539: a binding member's constant buffer, which compile_members resolves before any type reaches here
        else if (is_named(file, applied->object, "constants") && !is_valid(generic_named(file, applied->object)))
            report(diagnostic_kind::wrong_kind_of_name, file, where,
                   "`constants[T]` is a constant buffer of a binding, and stands as a binding member alone");
        else if (auto const generic = generic_named(file, applied->object); is_valid(generic))
        {
            // CHK-339: `ring[4, float]`, an instance of a generic struct, one argument per parameter and of its kind
            auto const arguments = ast_of(file).at(applied->arguments);
            auto const parameters = cc::vector<type_id>::create_copy_of(out.at(out.at(generic).arguments));
            auto required = parameters.size();
            while (required > 0 && is_valid(out.at(parameters[required - 1]).generic))
                --required;
            if (arguments.size() > parameters.size() || arguments.size() < required)
                report(diagnostic_kind::wrong_kind_of_name, file, where,
                       required == parameters.size() ? cc::format("{} takes {} argument{}", out.name_of(generic),
                                                                  parameters.size(), parameters.size() == 1 ? "" : "s")
                                                     : cc::format("{} takes {} to {} arguments", out.name_of(generic),
                                                                  required, parameters.size()));
            else
            {
                auto given = cc::vector<type_id>();
                auto bindings = cc::vector<type_id>();
                for (auto i = isize(0); i < parameters.size(); ++i)
                {
                    auto argument = checked_module::error_type;
                    if (i >= arguments.size())
                        argument = substitute(out.at(parameters[i]).generic, bindings);
                    else if (auto const& a = arguments[i]; a.name.empty() && !a.is_splat)
                        argument = type_argument_of(file, a.value, scope, parameters[i]);
                    if (argument == checked_module::error_type)
                        break;
                    given.push_back(argument);
                    bindings.push_back(parameters[i]);
                    bindings.push_back(argument);
                }
                if (given.size() == parameters.size())
                    result = instance_of(generic, given);
            }
        }
        else if (is_named(file, applied->object, "point_stream") || is_named(file, applied->object, "line_stream")
                 || is_named(file, applied->object, "triangle_stream") || is_named(file, applied->object, "mesh_output"))
            result = resolve_stream(file, expr, *applied, scope);
        else if (auto const applied_resource = resolve_resource_applied(file, expr, *applied);
                 applied_resource != type_id::none)
            result = applied_resource;
        else if (ast::is_valid(applied->object) && is_type_name(file, applied->object))
            result = resolve_array(file, expr, *applied, scope);
        // CHK-317: an array of functions, whose element type is no parameter's whole type
        else if (ast::is_valid(applied->object) && ast_of(file).at(applied->object).node.is<ast::function_type>())
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, applied->object),
                   "a function type is the type of a parameter, and of nothing else");
        else
            unsupported(file, where, "type arguments");
    }
    else if (e.node.is<ast::struct_type>())
        unsupported(file, where, "an anonymous struct type");
    else if (auto const* const fn = e.node.try_as<ast::function_type>())
    {
        // CHK-317: a parameter's type alone, and its parameters and result are value types
        auto parameters = cc::vector<type_id>();
        auto is_sound = true;
        for (auto const& p : ast_of(file).at(fn->parameters))
        {
            auto const t = ast::is_valid(p.type) ? resolve_value_type(file, p.type, scope) : checked_module::error_type;
            is_sound = is_sound && t != checked_module::error_type;
            parameters.push_back(t);
        }
        auto const r
            = ast::is_valid(fn->result) ? resolve_value_type(file, fn->result, scope) : checked_module::error_type;
        if (!is_whole_parameter_type)
            report(diagnostic_kind::wrong_kind_of_name, file, where,
                   "a function type is the type of a parameter, and of nothing else");
        else if (is_sound && r != checked_module::error_type)
            result = function_type(parameters, r);
    }
    else if (e.node.is<ast::tuple>())
        unsupported(file, where, "a tuple type");
    else if (auto const* const qualified = e.node.try_as<ast::member>())
    {
        // `m.name` where `m` names nothing at all is an unknown name, since that is what makes it no module
        auto const* const object
            = ast::is_valid(qualified->object) ? ast_of(file).at(qualified->object).node.try_as<ast::name>() : nullptr;
        if (object != nullptr && !is_type_parameter_name(text_of(file, object->where))
            && symbols_named(file, qualified->object, scope) == nullptr
            && (scope == nullptr || scope->find_local(text_of(file, object->where)) == nullptr))
            report(diagnostic_kind::unknown_name, file, object->where, text_of(file, object->where));
        else
            unsupported(file, where, "a qualified type name");
    }
    else if (auto const* const q = e.node.try_as<ast::qualified_type>())
    {
        auto const inner = resolve_type(file, q->type, scope);
        if (inner != checked_module::error_type)
            result = qualify_resource(file, expr, inner, q->access);
    }
    else if (!e.node.is<ast::invalid_expr>())
        unsupported(file, where, "this expression as a type");

    set_type(file, expr, result);
    return result;
}

type_id checker::resolve_value_type(i32 file,
                                    ast::expr_id expr,
                                    function_scope const* scope,
                                    bool allows_resource,
                                    bool allows_atomic)
{
    auto const type = resolve_type(file, expr, scope);
    if (type == checked_module::error_type)
        return type;
    // CHK-302: a stream is a geometry stage's parameter, and no value
    if (out.at(type).kind == type_kind::stream)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, expr),
               "a stream is what a geometry stage appends to, a parameter of its entry point and no value");
        return checked_module::error_type;
    }
    // CHK-297: an atomic stands in a `mut buffer` or in workgroup memory, and no value holds one; a `mut` parameter
    // names the caller's
    if (holds_atomic(type) && !(allows_atomic && out.at(type).kind == type_kind::atomic))
    {
        report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, expr),
               "an atomic is memory in a `mut buffer` or a @workgroup binding, and never a value");
        return checked_module::error_type;
    }
    // CHK-286: a binding array is a binding member, whose length only the host knows
    auto innermost = type;
    while (out.at(innermost).kind == type_kind::array)
    {
        if (out.at(innermost).count == 0 && !is_valid(out.at(innermost).count_parameter))
        {
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, expr),
                   "an array without a length is a binding array, which only a binding member may be");
            return checked_module::error_type;
        }
        innermost = out.at(innermost).element;
    }
    if (!is_resource(out.at(innermost).kind))
        return type;
    if (innermost != type)
    {
        unsupported(file, span_of(file, expr), "an array of resources as a value; a binding array is a binding member");
        return checked_module::error_type;
    }
    if (allows_resource)
        return type;
    unsupported(file, span_of(file, expr),
                out.at(type).kind == type_kind::buffer
                    ? "a buffer as a value; a buffer is a binding member, read as `values[i]`"
                    : "a texture, an image or a sampler as a value; each is a binding member, handed to a builtin");
    return checked_module::error_type;
}

type_id checker::type_of_builtin(cc::string_view name, i32 file, source_span where)
{
    auto const* const found = prelude_names.get_ptr(name);
    if (found != nullptr && !found->empty())
    {
        auto const id = found->front();
        auto const kind = out.at(id).kind;
        if ((kind == symbol_kind::structure || kind == symbol_kind::enumeration)
            && demand(id, file, where) == symbol_state::checked && is_valid(out.at(id).intrinsic_type))
            return out.at(id).type;
    }
    report(diagnostic_kind::unknown_name, file, where, cc::format("{}, which the prelude must declare @builtin", name));
    return checked_module::error_type;
}

cc::string checker::vector_name_of(type_id element, isize count) const
{
    // CHK-384: the element types that have a vector family, each named after it and its width
    cc::string_view const families[]
        = {"float", "int", "uint", "bool", "half", "short", "ushort", "long", "ulong", "double"};
    if (element == checked_module::error_type || out.builtin_type_of(element) == nullptr)
        return {};
    for (auto const family : families)
        if (out.name_of(element) == family)
            return cc::format("{}{}", family, count);
    return {};
}

// ---- structs and bindings -------------------------------------------------------------------------------------------

ast::range_of<member_info> checker::compile_members(i32 file,
                                                    ast::range_of<ast::decl_id> members,
                                                    bool is_struct,
                                                    bool is_target_struct,
                                                    bool is_vertex_struct,
                                                    bool is_workgroup)
{
    auto const& ast = ast_of(file);
    auto const owner = is_struct ? cc::string_view("a struct field") : cc::string_view("a binding member");
    auto collected = cc::vector<member_info>();
    // `@sampler(name)` of a member, resolved once every member is known, since the sampler may stand below it
    struct named_sampler
    {
        isize member;
        ast::attribute const* attribute;
        cc::string name;
    };
    auto named_samplers = cc::vector<named_sampler>();

    for (auto const member : ast.at(members))
    {
        auto const& d = ast.at(member);
        auto const where = span_of(file, member);

        // CHK-292: workgroup memory holds values, which a sampler is none of
        if (auto const* const smp = d.node.try_as<ast::sampler_decl>(); smp != nullptr && is_workgroup)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, smp->name,
                   "a @workgroup binding holds values the workgroup shares, and a sampler is none");
            continue;
        }
        if (auto const* const smp = d.node.try_as<ast::sampler_decl>(); smp != nullptr && !is_struct)
        {
            // CHK-204: a static sampler of the group, a member whose type is the sampler its settings make.
            auto const name = text_of(file, smp->name);
            auto is_duplicate = false;
            for (auto const& other : collected)
                is_duplicate = is_duplicate || other.name == name;
            if (is_duplicate)
            {
                report(diagnostic_kind::duplicate_declaration, file, smp->name, name);
                continue;
            }
            judge_attributes(file, d.attributes, {}, owner);
            auto const state = compile_sampler(file, *smp);
            collected.push_back({
                .name = name,
                .type = resource_type({.kind = type_kind::sampler, .is_comparison = state.compare >= 0}),
                .static_sampler = i32(out.samplers.size()),
            });
            out.samplers.push_back(state);
            continue;
        }
        // A struct's properties and methods are functions of its type scope, compiled as symbols of their own.
        auto const is_function = d.node.is<ast::property_decl>() || d.node.is<ast::fun_decl>();
        if (is_function && !is_struct)
            unsupported(file, where, d.node.is<ast::property_decl>() ? "a property of a binding" : "a method");
        // a `require` of a binding is read by compile_binding, and one in a struct was reported by the AST pass
        // a struct's cases are compiled with it, by `compile_struct_cases`
        else if (!is_function && !d.node.is<ast::field_decl>() && !d.node.is<ast::invalid_decl>()
                 && !d.node.is<ast::test_decl>() && !d.node.is<ast::require_decl>()
                 && !(is_struct && d.node.is<ast::struct_case_decl>()))
            unsupported(file, where, "this member");

        auto const* const line = d.node.try_as<ast::field_decl>();
        if (line == nullptr || !ast::is_valid(line->field))
            continue;

        auto const& f = ast.at(line->field);
        if (f.name.empty())
            continue;
        auto const name = text_of(file, f.name);
        // CHK-548: a field `@cases` shares is a variant field, which `compile_struct_cases` places
        if (is_struct && find_attribute(file, f.attributes, "cases") != nullptr)
            continue;

        cc::string_view const known_on_field[]
            = {"position",    "layer",          "viewport_index", "per_instance",   "stream",
               "interpolate", "per_draw",       "edge_factors",   "inside_factors", "bits",
               "absent",      "clip_distances", "invariant"};
        // CHK-276: a `@pixel struct` member may be the depth or the sample mask rather than a color target
        cc::string_view const known_on_pixel_field[]
            = {"position", "per_instance", "stream", "interpolate", "depth", "sample_mask"};
        // CHK-275: on a `@vertex struct` member `@format` is the member's own bytes, never a pipeline setting
        cc::string_view const known_on_vertex_field[] = {"position", "per_instance", "stream", "interpolate", "format"};
        cc::string_view const known_on_member[] = {"unfilterable", "non_filtering", "sampler", "coherent", "atomic",
                                                   "padding",      "gradient",      "tangent", "no_diff"};
        judge_attributes(file, f.attributes,
                         !is_struct         ? cc::span<cc::string_view const>(known_on_member)
                         : is_vertex_struct ? cc::span<cc::string_view const>(known_on_vertex_field)
                         : is_target_struct ? cc::span<cc::string_view const>(known_on_pixel_field)
                                            : cc::span<cc::string_view const>(known_on_field),
                         owner, is_target_struct ? setting_scope::target : setting_scope::none);
        judge_attributes(file, d.attributes, {}, owner);
        if (f.is_mut)
            unsupported(file, f.name, "a mut member");
        if (!is_struct && f.is_named_only)
            unsupported(file, f.name, "a named-only binding member");

        auto is_duplicate = false;
        for (auto const& other : collected)
            is_duplicate = is_duplicate || other.name == name;
        if (is_duplicate)
        {
            report(diagnostic_kind::duplicate_declaration, file, f.name, name);
            continue;
        }

        auto type = checked_module::error_type;
        auto const is_constants_buffer = !is_struct && is_constants_buffer_type(file, f.type);
        if (is_constants_buffer)
            type = resolve_constants_buffer(file, f.type, is_workgroup);
        else if (ast::is_valid(f.type))
            type = is_struct ? resolve_value_type(file, f.type) : resolve_type(file, f.type);
        else
            report(diagnostic_kind::missing_type, file, f.name, name);

        // CHK-296: an atomic is memory the shader updates, which a constant block is not, and a read-only buffer is not
        if (!is_struct && !is_workgroup && type != checked_module::error_type && holds_atomic(type))
        {
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, f.type),
                   "an atomic stands in a `mut buffer` or a @workgroup binding, and a constant block holds none");
            type = checked_module::error_type;
        }
        if (!is_struct && type != checked_module::error_type && out.at(type).kind == type_kind::buffer
            && out.at(out.at(type).element).kind == type_kind::atomic && !out.at(type).is_mut)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, f.type),
                   "a buffer of atomics is written by every update, so it is a `mut buffer`");
            type = checked_module::error_type;
        }
        if (is_workgroup && type != checked_module::error_type && holds_resource(type))
        {
            report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, f.type),
                   cc::format("a @workgroup binding holds values the workgroup shares, and {} is a resource",
                              out.name_of(type)));
            type = checked_module::error_type;
        }
        // CHK-397: a value of function bodies alone has no layout in any memory yet, workgroup memory included
        // It is judged before an array is, so the detail names it rather than the array holding it.
        if (!is_struct && type != checked_module::error_type)
            if (auto const found = local_only_path(type, true); !found.path.empty())
            {
                // the path is named from what a block or a buffer holds, as CHK-291 names an array's
                auto root = type;
                auto is_buffer = false;
                while (out.at(root).kind == type_kind::array || out.at(root).kind == type_kind::buffer)
                {
                    is_buffer = is_buffer || out.at(root).kind == type_kind::buffer;
                    root = out.at(root).element;
                }
                unsupported(
                    file, span_of(file, f.type),
                    cc::format("a {} in {}{}, which only a function body holds, since {}", out.name_of(found.type),
                               is_workgroup ? "workgroup memory"
                               : is_buffer  ? "a buffer's element"
                                            : "a constant block",
                               // a member that is one itself is named, as a deeper one is by its path
                               found.path.starts_with(":") ? cc::format(", as its member {}", name)
                                                           : cc::format(", {}{}", out.name_of(root), found.path),
                               found.reason));
                type = checked_module::error_type;
            }

        // CHK-291: an array's layout in a block is the struct-buffer work's to settle
        if (!is_struct && !is_workgroup && type != checked_module::error_type && out.at(type).kind == type_kind::array)
        {
            auto const& t = out.at(type);
            auto const& element = out.at(t.element);
            // `float[2, 3]` is an array of values, whose innermost element says so
            auto innermost = t.element;
            while (out.at(innermost).kind == type_kind::array)
                innermost = out.at(innermost).element;
            // EMIT-172: `@padding(.every_element)` starts each element of a one-dimensional array of values on a row
            auto const* const rows = find_attribute(file, f.attributes, "padding");
            auto const asks_rows
                = rows != nullptr && ast_of(file).at(rows->arguments).size() == 1
               && ast::is_valid(ast_of(file).at(rows->arguments)[0].value)
               && text_of(file, span_of(file, ast_of(file).at(rows->arguments)[0].value)) == ".every_element"
               && out.builtin_type_of(t.element) != nullptr;
            if (!is_resource(out.at(innermost).kind))
            {
                if (auto const path = asks_rows ? cc::string() : sub_row_array_path(type); !path.empty())
                {
                    auto const stride = out.builtin_type_of(t.element) != nullptr ? natural_stride_of(t.element) : 0;
                    unsupported(file, span_of(file, f.type),
                                path.starts_with(":") && stride > 0
                                    ? cc::format("an array of {} in a constant block, whose element strides by {} "
                                                 "bytes, "
                                                 "short of a 16-byte row, which a runtime index needs",
                                                 out.name_of(t.element), stride)
                                    : cc::format("an array in a constant block, {}{}, whose element strides by less "
                                                 "than a 16-byte row, which a runtime index needs",
                                                 out.name_of(type), path.starts_with(":") ? cc::string() : path));
                    type = checked_module::error_type;
                }
            }
            // CHK-299: a binding array is `count` consecutive slots of one resource, which a device grants
            else if (element.kind == type_kind::array)
            {
                unsupported(file, span_of(file, f.type), "a binding array of more than one dimension");
                type = checked_module::error_type;
            }
            // CHK-299: sg binds a sampler array per group, element by element, and sizes none per group
            else if (element.kind == type_kind::sampler && t.count == 0)
            {
                unsupported(file, span_of(file, f.type), "an unbounded array of samplers");
                type = checked_module::error_type;
            }
            // CHK-490: the host sizes an unbounded array per group, which both APIs allow at a group's end alone
            else if (t.count == 0)
            {
                auto const all = ast.at(members);
                if (member != all[all.size() - 1])
                {
                    report(diagnostic_kind::member_not_allowed_here, file, span_of(file, f.type),
                           cc::format("{} is an unbounded binding array, which is its binding's last member",
                                      out.name_of(type)));
                    type = checked_module::error_type;
                }
                else
                {
                    judge_feature(file, span_of(file, f.type), "a binding array", feature::binding_arrays);
                    judge_feature(file, span_of(file, f.type), "an unbounded binding array",
                                  feature::unbounded_binding_arrays);
                }
            }
            // one slot is a plain member, and never a binding array
            else if (t.count == 1)
            {
                report(diagnostic_kind::invalid_constant_argument, file, span_of(file, f.type),
                       cc::format("{} is a binding array of one element; a binding array has at least 2, and one "
                                  "resource is a plain member: `{}`",
                                  out.name_of(type), out.name_of(t.element)));
                type = checked_module::error_type;
            }
            else
                judge_feature(file, span_of(file, f.type), "a binding array", feature::binding_arrays);
        }
        // CHK-291: an array deeper in a block's struct strides by whole rows, and a buffer's element is no array itself
        else if (!is_struct && !is_workgroup && type != checked_module::error_type)
        {
            auto const& t = out.at(type);
            auto const is_buffer = t.kind == type_kind::buffer;
            auto const root = is_buffer ? t.element : type;
            if (is_buffer && out.builtin_type_of(root) == nullptr && out.at(root).kind == type_kind::array)
            {
                unsupported(
                    file, span_of(file, f.type),
                    cc::format("an array as a buffer's element, {}; a struct holding it is one", out.name_of(root)));
                type = checked_module::error_type;
            }
            else if (auto const path = is_buffer ? cc::string() : sub_row_array_path(root); !path.empty())
            {
                unsupported(file, span_of(file, f.type),
                            cc::format("an array in a constant block, {}{}, whose element strides by less than a "
                                       "16-byte "
                                       "row, which a runtime index needs",
                                       out.name_of(root), path));
                type = checked_module::error_type;
            }
        }

        // CHK-214: a binding member is a slot of the group's layout, and a void one fills none.
        if (!is_struct && type == checked_module::void_type)
        {
            report(diagnostic_kind::type_mismatch, file, span_of(file, f.type),
                   cc::format("{} is void, and a binding member has to hold something", name));
            type = checked_module::error_type;
        }

        // CHK-202 and CHK-203: each attribute names what only one kind of member can be.
        auto const* const unfilterable = find_attribute(file, f.attributes, "unfilterable");
        auto const* const non_filtering = find_attribute(file, f.attributes, "non_filtering");
        auto const& t = out.at(type);
        if (unfilterable != nullptr && type != checked_module::error_type
            && (t.kind != type_kind::texture || t.is_depth || !out.name_of(t.element).starts_with("float")))
            report(diagnostic_kind::wrong_kind_of_name, file, unfilterable->name,
                   "only a texture of floats is filtered, so only one can be @unfilterable");
        if (non_filtering != nullptr && type != checked_module::error_type
            && (t.kind != type_kind::sampler || t.is_comparison))
            report(diagnostic_kind::wrong_kind_of_name, file, non_filtering->name,
                   "only a `sampler` member can be @non_filtering");

        // CHK-368 and CHK-372: what a written resource is besides its type, said of the element of a binding array
        auto const* const coherent = is_struct ? nullptr : find_attribute(file, f.attributes, "coherent");
        auto const* const atomic = is_struct ? nullptr : find_attribute(file, f.attributes, "atomic");
        auto is_coherent = false;
        auto innermost = type;
        while (innermost != checked_module::error_type && out.at(innermost).kind == type_kind::array)
            innermost = out.at(innermost).element;
        if (coherent != nullptr && type != checked_module::error_type)
        {
            auto const& r = out.at(innermost);
            if (((r.kind == type_kind::buffer || r.kind == type_kind::bytes) && r.is_mut)
                || (r.kind == type_kind::image && r.access == access_mode::read_write))
            {
                judge_feature(file, coherent->name, "a @coherent member", feature::device_coherence);
                is_coherent = true;
            }
            else
                report(diagnostic_kind::wrong_kind_of_name, file, coherent->name,
                       "only a `mut buffer`, `mut bytes` or a `mut` image is written by one workgroup for another, so "
                       "only one can be @coherent");
        }
        if (atomic != nullptr && type != checked_module::error_type)
        {
            auto const& r = out.at(innermost);
            auto const format
                = r.kind == type_kind::image && r.format >= 0 ? k_image_formats[r.format].name : cc::string_view();
            if (r.kind != type_kind::image || r.access != access_mode::read_write
                || (format != "r32_uint" && format != "r32_sint"))
                report(diagnostic_kind::wrong_kind_of_name, file, atomic->name,
                       "only a `mut` image of .r32_uint or .r32_sint has atomic texels, so only one can be @atomic");
            else
            {
                judge_feature(file, atomic->name, "an @atomic image", feature::image_atomics);
                auto texels = r;
                texels.is_atomic = true;
                auto const atomic_image = resource_type(cc::move(texels));
                type = innermost == type ? atomic_image : array_type(atomic_image, out.at(type).count);
            }
        }

        // CHK-382: a binding member holding a 16-bit value is a form some device lacks, as CHK-201 judges one
        if (!is_struct && type != checked_module::error_type)
        {
            auto const needs = features_of_type(type);
            for (auto i = isize(0); i < k_feature_count; ++i)
                if (needs.has(feature(i)))
                    judge_feature(file, span_of(file, f.type), cc::format("a value of {}", out.name_of(type)),
                                  feature(i));
            // CHK-381: a buffer strides by whole 4-byte words, which an element of 16-bit values may not fill
            auto const& buffer = out.at(innermost);
            if (buffer.kind == type_kind::buffer && storage_size_of(buffer.element) % 4 != 0)
            {
                unsupported(file, span_of(file, f.type),
                            cc::format("a buffer of {}, whose element takes {} bytes, which is no whole number of "
                                       "4-byte words",
                                       out.name_of(buffer.element), storage_size_of(buffer.element)));
                type = checked_module::error_type;
            }
        }

        // CHK-369: a member's own padding is its buffer's elements', and a constant takes its block's
        auto const* const padded = is_struct ? nullptr : find_attribute(file, f.attributes, "padding");
        auto member_padding = padding_of(file, padded);
        auto const is_value_array = type != checked_module::error_type && out.builtin_type_of(type) == nullptr
                                 && out.at(type).kind == type_kind::array
                                 && out.builtin_type_of(out.at(type).element) != nullptr;
        if (padded != nullptr && type != checked_module::error_type && member_padding == padding_kind::every_element
            && (is_workgroup || !is_value_array))
        {
            report(diagnostic_kind::wrong_kind_of_name, file, padded->name,
                   "@padding(.every_element) starts each element of a constant block's array of values on a row, and "
                   "this is none");
            member_padding = padding_kind::natural;
        }
        else if (padded != nullptr && type != checked_module::error_type && member_padding == padding_kind::none
                 && out.at(innermost).kind != type_kind::buffer)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, padded->name,
                   is_workgroup ? "@padding places memory a host fills, and @workgroup memory has none a host sees"
                                : "only a buffer member places its own elements; a constant takes its block's "
                                  "@padding, written on the binding");
            member_padding = padding_kind::natural;
        }

        // CHK-393: a value that is the same across a draw crosses flat, which interpolating could only round
        auto const* const interpolate = find_attribute(file, f.attributes, "interpolate");
        auto const is_per_draw = is_struct && find_attribute(file, f.attributes, "per_draw") != nullptr;
        auto interpolated = interpolation_of(file, interpolate);
        if (is_per_draw && interpolate == nullptr)
            interpolated = {.kind = interpolation::kind_t::flat};
        collected.push_back({
            .name = name,
            .type = type,
            .field = line->field,
            .is_position = find_attribute(file, f.attributes, "position") != nullptr,
            .is_invariant = find_attribute(file, f.attributes, "invariant") != nullptr,
            .is_layer = find_attribute(file, f.attributes, "layer") != nullptr,
            .is_viewport_index = find_attribute(file, f.attributes, "viewport_index") != nullptr,
            .is_clip_distances = clip_distances_of(file, find_attribute(file, f.attributes, "clip_distances")),
            .interpolate = interpolated,
            .has_interpolate = interpolate != nullptr,
            .is_per_draw = is_per_draw,
            .output = is_target_struct ? pixel_output_of(file, f.attributes, type, name) : pixel_output::color,
            .factor = find_attribute(file, f.attributes, "edge_factors") != nullptr   ? tessellation_factor::edge
                    : find_attribute(file, f.attributes, "inside_factors") != nullptr ? tessellation_factor::inside
                                                                                      : tessellation_factor::none,
            .vertex_format = is_vertex_struct ? vertex_format_of(file, find_attribute(file, f.attributes, "format"), type)
                                              : cc::string(),
            .is_per_instance = find_attribute(file, f.attributes, "per_instance") != nullptr,
            .stream = name_argument_of(file, find_attribute(file, f.attributes, "stream")),
            .is_unfilterable = unfilterable != nullptr,
            .is_non_filtering = non_filtering != nullptr,
            .is_coherent = is_coherent,
            .is_constants_buffer = is_constants_buffer && type != checked_module::error_type,
            .padding = member_padding,
        });
        if (is_struct)
            read_field_range(file, f, collected.back());
        else if (ast::is_valid(f.range))
            unsupported(file, span_of(file, f.range), "a range on a binding member");
        // CHK-526: where a field stands in one target's record, which a struct with a target layout alone says
        if (auto const* const bits = is_struct ? find_attribute(file, f.attributes, "bits") : nullptr)
        {
            auto const arguments = ast.at(bits->arguments);
            auto const count = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                                 ? constant_count(file, arguments[0].value)
                                 : cc::optional<i32>();
            if (!count.has_value() || count.value() < 1 || count.value() > 32)
                report(diagnostic_kind::invalid_attribute_arguments, file, bits->name,
                       "@bits takes how many bits of a 32-bit word the field takes, 1 to 32: `@bits(9)`");
            else if (type != checked_module::error_type && out.name_of(type) != "uint")
                report(diagnostic_kind::invalid_attribute_arguments, file, bits->name,
                       cc::format("@bits packs a uint, and {} is {}", name, out.name_of(type)));
            else
                collected.back().layout_bits = count.value();
        }
        collected.back().is_absent = is_struct && find_attribute(file, f.attributes, "absent") != nullptr;
        // PROTOTYPE (libs/graphics/shaped-graphics-language/docs/spec/incubator/autodiff.md): kept as written, and resolved where a derivative reads the buffer, since the
        // binding it names may come later in the file
        for (auto const which : {cc::string_view("gradient"), cc::string_view("tangent")})
        {
            auto const* const a = is_struct ? nullptr : find_attribute(file, f.attributes, which);
            if (a == nullptr)
                continue;
            auto const arguments = ast.at(a->arguments);
            if (arguments.size() != 1 || !arguments[0].name.empty() || !ast::is_valid(arguments[0].value))
            {
                report(diagnostic_kind::invalid_attribute_arguments, file, a->name,
                       cc::format("@{0} takes the buffer it pairs with: `@{0}(training.{0}s)`", which));
                continue;
            }
            if (auto const& r = out.at(innermost);
                type != checked_module::error_type && r.kind != type_kind::buffer && r.kind != type_kind::texture)
            {
                report(
                    diagnostic_kind::wrong_kind_of_name, file, a->name,
                    cc::format("only a buffer's or a texture's read is differentiated, so only they take a @{}", which));
                continue;
            }
            (which == "gradient" ? collected.back().gradient : collected.back().tangent)
                = cc::string(text_of(file, span_of(file, arguments[0].value)));
        }
        // PROTOTYPE (autodiff): a texture whose texels a derivative holds constant, its sample changing with its coordinate
        if (auto const* const held = is_struct ? nullptr : find_attribute(file, f.attributes, "no_diff"))
        {
            if (type != checked_module::error_type && out.at(innermost).kind != type_kind::texture)
                report(diagnostic_kind::wrong_kind_of_name, file, held->name,
                       "@no_diff on a binding member holds a texture's texels constant, so only a texture takes it");
            else
                collected.back().is_no_diff = true;
        }
        if (auto const* const named = is_struct ? nullptr : find_attribute(file, f.attributes, "sampler"))
            named_samplers.push_back(
                {.member = collected.size() - 1, .attribute = named, .name = name_argument_of(file, named)});
    }

    // CHK-279: a texture names a sampler of its binding or its file, which its sampling calls take when they name none
    for (auto const& n : named_samplers)
    {
        auto& m = collected[n.member];
        if (n.name.empty() || m.type == checked_module::error_type)
            continue;
        // a binding array's elements are what it samples
        auto sampled = m.type;
        if (out.at(sampled).kind == type_kind::array)
            sampled = out.at(sampled).element;
        if (auto const& t = out.at(sampled); t.kind != type_kind::texture)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, n.attribute->name,
                   "only a texture is sampled, so only one takes a @sampler");
            continue;
        }
        auto found = isize(-1);
        for (auto i = isize(0); i < collected.size(); ++i)
            if (collected[i].name == n.name)
                found = i;
        auto const where = span_of(file, ast_of(file).at(n.attribute->arguments)[0].value);
        if (found < 0)
        {
            // a member of the binding hides a file-scope name
            auto const* const seen = seen_from(file, n.name);
            if (seen == nullptr || seen->empty())
            {
                report(diagnostic_kind::unknown_member, file, where,
                       cc::format("neither the binding nor its file has a sampler {}", n.name));
                continue;
            }
            auto const symbol = seen->front();
            if (out.at(symbol).kind != symbol_kind::sampler)
            {
                report(diagnostic_kind::wrong_kind_of_name, file, where, cc::format("{} is no sampler", n.name));
                continue;
            }
            // one that failed is kept, so a call through it is silent rather than `missing-sampler`
            demand(symbol, file, where);
            m.default_file_sampler = symbol;
            continue;
        }
        if (collected[found].type != checked_module::error_type
            && out.at(collected[found].type).kind != type_kind::sampler)
        {
            report(diagnostic_kind::wrong_kind_of_name, file, where, cc::format("{} is no sampler", n.name));
            continue;
        }
        m.default_sampler = i32(found);
    }


    auto const range = ast::range_of<member_info>{.first = u32(out.members.size()), .count = u32(collected.size())};
    out.members.push_back_range(collected);
    return range;
}

void checker::compile_struct(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const decl = out.at(id).declaration;
    auto const& d = ast_of(file).at(decl);
    auto const& s = d.node.as<ast::struct_decl>();

    auto const is_vertex = find_attribute(file, d.attributes, "vertex") != nullptr;
    auto const is_pixel = find_attribute(file, d.attributes, "pixel") != nullptr;

    // An edge struct's attributes may be pipeline settings, which every pipeline it is an edge of starts from.
    cc::string_view const known[] = {"builtin",  "vertex",  "pixel",         "shadowable", "no_padding",
                                     "internal", "swizzle", "target_layout", "tangent",    "tag"};
    judge_attributes(file, d.attributes, known, "a struct",
                     is_vertex || is_pixel ? setting_scope::description : setting_scope::none);

    auto const is_builtin = find_attribute(file, d.attributes, "builtin") != nullptr;
    if (is_builtin)
    {
        auto const intrinsic = builtins.find_type(out.at(id).name);
        if (is_valid(intrinsic))
            out.symbols.own(index_of(id)).intrinsic_type = intrinsic;
        else
            report(diagnostic_kind::unknown_builtin, file, s.name, out.at(id).name);
    }
    else if (s.is_opaque)
        report(diagnostic_kind::opaque_struct_needs_builtin, file, s.name, out.at(id).name);

    if (is_vertex && is_pixel)
        unsupported(file, s.name, "a struct of two stages");

    // CHK-339: a generic struct's parameters, types and values, which its members may name
    auto parameters = cc::vector<type_id>();
    auto are_parameters_failed = false;
    for (auto const& p : ast_of(file).at(s.type_parameters))
    {
        parameters.push_back(declare_type_parameter(file, p, id, are_parameters_failed));
        type_parameter_names.push_back({text_of(file, p.name), parameters.back()});
    }
    if (are_parameters_failed)
    {
        type_parameter_names.resize_down_to(type_parameter_names.size() - parameters.size());
        out.symbols.own(index_of(id)).state = symbol_state::failed;
        return;
    }
    auto const members = compile_members(file, s.members, true, is_pixel, is_vertex);
    type_parameter_names.resize_down_to(type_parameter_names.size() - parameters.size());
    for (auto const& m : out.at(members))
        (void)refuse_held_layout(file, span_of(file, ast_of(file).at(m.field).type), m.type, "a struct field");
    // CHK-526: a field's place in a target's record is a branch's of a struct with a target layout
    if (find_attribute(file, d.attributes, "target_layout") == nullptr)
        for (auto const& m : out.at(members))
            if (m.layout_bits != 0 || m.is_absent)
                report(diagnostic_kind::invalid_attribute_arguments, file, span_of(file, ast_of(file).at(m.field).type),
                       cc::format("{} is placed by @bits or @absent, which a branch of a @target_layout struct alone "
                                  "says",
                                  m.name));
    // CHK-328: a ray type's member is the payload its stages take, which is a struct
    if (s.is_ray_set)
        for (auto const& m : out.at(members))
            if (m.type != checked_module::error_type
                && (out.at(m.type).kind != type_kind::structure || out.builtin_type_of(m.type) != nullptr))
                report(diagnostic_kind::invalid_pipeline, file, span_of(file, ast_of(file).at(m.field).type),
                       cc::format("{} is a ray type, whose payload is a struct, and this is {}", m.name,
                                  out.name_of(m.type)));
            // CHK-397: a payload is ray data each target lays out, which a value of function bodies alone is not
            else if (auto const found = local_only_path(m.type);
                     m.type != checked_module::error_type && !found.path.empty())
                unsupported(file, span_of(file, ast_of(file).at(m.field).type),
                            cc::format("a {} in a ray payload, {}{}, which no ray payload carries yet, since {}",
                                       out.name_of(found.type), out.name_of(m.type), found.path, found.reason));

    // CHK-384: a swizzle names fields by their letters and is a vector of their one element type
    auto has_swizzles = false;
    auto swizzle_alias = cc::string();
    if (auto const* const swizzled = find_attribute(file, d.attributes, "swizzle"))
    {
        auto const fields = out.at(members);
        auto why = cc::string();
        if (fields.size() < 2 || fields.size() > 4)
            why = cc::format("a swizzle reads two to four fields, and {} has {}", out.at(id).name, fields.size());
        for (auto const& f : fields)
        {
            if (!why.empty() || f.type == checked_module::error_type || fields[0].type == checked_module::error_type)
                continue;
            if (f.name.size() != 1)
                why = cc::format("{} is no one-letter field, and a swizzle names its fields by their letters", f.name);
            else if (f.type != fields[0].type)
                why = cc::format("{} is {} and {} is {}, and a swizzle's fields are of one type", f.name,
                                 out.name_of(f.type), fields[0].name, out.name_of(fields[0].type));
            else if (vector_name_of(f.type, 2).empty())
                why = cc::format("{} is {}, which has no vectors", f.name, out.name_of(f.type));
        }
        // CHK-409: `@swizzle(rgba)` gives every field a second letter, which no field already uses
        auto const arguments = ast_of(file).at(swizzled->arguments);
        if (why.empty() && !arguments.empty())
        {
            auto const* const letters = arguments.size() == 1 && arguments[0].name.empty() && !arguments[0].is_splat
                                             && ast::is_valid(arguments[0].value)
                                          ? ast_of(file).at(arguments[0].value).node.try_as<ast::name>()
                                          : nullptr;
            auto const alias = letters != nullptr ? text_of(file, letters->where) : cc::string_view();
            if (alias.size() != fields.size())
                why = cc::format("@swizzle takes one more letter per field, {} of them in order: `@swizzle(rgba)`",
                                 fields.size());
            for (auto i = isize(0); why.empty() && i < alias.size(); ++i)
                for (auto k = isize(0); why.empty() && k < alias.size(); ++k)
                    if ((k != i && alias[k] == alias[i]) || fields[k].name[0] == alias[i])
                        why = cc::format("{} names two fields, and each letter of a swizzle names one", alias[i]);
            if (why.empty())
                swizzle_alias = cc::string(alias);
        }
        if (!why.empty())
            report(diagnostic_kind::invalid_attribute_arguments, file, swizzled->name, why);
        auto is_typed = !fields.empty();
        for (auto const& f : fields)
            is_typed = is_typed && f.type != checked_module::error_type;
        has_swizzles = why.empty() && is_typed;
    }

    // The type exists only now, so a field that needs its own struct found a cycle and not a type.
    auto const type = type_id(out.types.size());
    out.types.push_back({
        .kind = type_kind::structure,
        .symbol = id,
        .members = members,
        .is_opaque = s.is_opaque,
        // A struct has no compute edge: a compute entry point has no stage struct at all.
        .edge = stage_of(is_vertex, is_pixel, false, false, false, false, false, false),
        .is_no_padding = find_attribute(file, d.attributes, "no_padding") != nullptr,
        .has_swizzles = has_swizzles,
        .swizzle_alias = has_swizzles ? cc::move(swizzle_alias) : cc::string(),
        .element = parameters.empty() ? type_id::none : parameters[0],
        .is_template = !parameters.empty(),
        .arguments = {.first = u32(out.type_lists.size()), .count = u32(parameters.size())},
    });
    out.type_lists.push_back_range(parameters);
    out.symbols.own(index_of(id)).type = type;

    // CHK-540: a struct whose block declares cases is one carrier whatever its case
    if (declares_cases(ast_of(file), s))
        compile_struct_cases(id, type, file, s);
    else
    {
        if (auto const* const tag = find_attribute(file, d.attributes, "tag"))
            report(diagnostic_kind::invalid_attribute_arguments, file, tag->name,
                   "@tag says where a struct with cases holds its case, and this struct has none");
        for (auto const member : ast_of(file).at(s.members))
            if (auto const* const fd = ast_of(file).at(member).node.try_as<ast::field_decl>();
                fd != nullptr && ast::is_valid(fd->field))
                if (auto const* const shared = find_attribute(file, ast_of(file).at(fd->field).attributes, "cases"))
                    report(diagnostic_kind::invalid_attribute_arguments, file, shared->name,
                           "@cases shares a field among cases of a struct, and this struct has none");
    }

    // DIFF-37: a struct may say which struct its change is, whose fields name the fields they change
    if (auto const* const declared = find_attribute(file, d.attributes, "tangent"))
        declare_tangent(file, type, *declared, !parameters.empty());

    // CHK-522: a struct SGL ships may stand in each target's own order, a branch of fields per target
    auto const* const layout = find_attribute(file, d.attributes, "target_layout");
    if (layout != nullptr && !is_shipped_module_file(file))
        unsupported(file, layout->name, "@target_layout on a struct outside the modules SGL ships");
    else if (layout != nullptr && (s.branches.empty() || !parameters.empty()))
        report(diagnostic_kind::invalid_attribute_arguments, file, layout->name,
               "@target_layout lays a struct out per target, so its body is a const if chain of fields, and it is no "
               "generic");
    else if (layout != nullptr)
    {
        out.types.own(index_of(type)).has_target_layout = true;
        compile_layout_branches(id, type, file, s, members);
        return;
    }
    // CHK-432: a body that is one `const if` chain spells the type per compile, and its SGL branch is its fields
    if (!s.branches.empty())
    {
        if (!parameters.empty())
            unsupported(file, s.name, "a generic struct whose body is a const if chain");
        auto const has_fields = compile_type_branches(id, file, s);
        out.types.own(index_of(type)).is_text_type = true;
        out.types.own(index_of(type)).is_opaque = !has_fields;
    }
}

void checker::compile_alias(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const decl = out.at(id).declaration;
    auto const& ast = ast_of(file);
    cc::string_view const known[] = {"shadowable", "internal"};
    judge_attributes(file, ast.at(decl).attributes, known, "a type alias");
    // the value may be a function type, which each use of the alias then judges as CHK-317 does
    allows_function_type = true;
    auto const type = resolve_type(file, ast.at(decl).node.as<ast::type_decl>().value, nullptr);
    auto& s = out.symbols.own(index_of(id));
    if (type == checked_module::error_type)
        s.state = symbol_state::failed;
    else
        s.type = type;
}

symbol_id checker::declared_type_of(symbol_id id, i32 file, source_span where)
{
    auto const kind = out.at(id).kind;
    if (kind == symbol_kind::structure || kind == symbol_kind::enumeration)
        return id;
    if (kind != symbol_kind::alias || demand(id, file, where) != symbol_state::checked)
        return symbol_id::none;
    auto const& type = out.at(out.at(id).type);
    if (type.kind != type_kind::structure && type.kind != type_kind::enumeration)
        return symbol_id::none;
    return type.symbol;
}

void checker::compile_enum(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const decl = out.at(id).declaration;
    auto const& ast = ast_of(file);
    auto const& e = ast.at(decl).node.as<ast::enum_decl>();

    cc::string_view const known[] = {"builtin", "shadowable", "bitflags", "internal"};
    judge_attributes(file, ast.at(decl).attributes, known, "an enum");
    // CHK-321: a builtin enum's cases may be bits, whose `|`, `&` and `has` its registry gives; a program's waits
    if (auto const* const flags = find_attribute(file, ast.at(decl).attributes, "bitflags");
        flags != nullptr && find_attribute(file, ast.at(decl).attributes, "builtin") == nullptr)
        unsupported(file, flags->name, "@bitflags on an enum of the program");
    // A builtin enum is written as its record says, `bool` as the target's bool, and not as the `int` of its cases.
    if (find_attribute(file, ast.at(decl).attributes, "builtin") != nullptr)
    {
        auto const intrinsic = builtins.find_type(out.at(id).name);
        if (is_valid(intrinsic))
            out.symbols.own(index_of(id)).intrinsic_type = intrinsic;
        else
            report(diagnostic_kind::unknown_builtin, file, e.name, out.at(id).name);
    }

    auto collected = cc::vector<enum_case_info>();
    auto next_value = cc::optional<i32>(0);

    for (auto const member : ast.at(e.members))
    {
        auto const& d = ast.at(member);
        auto const where = span_of(file, member);

        auto const* const c = d.node.try_as<ast::enum_case_decl>();
        if (c == nullptr)
        {
            // A field in an `enum` is a normal error the AST pass already reported (AST-86).
            // Its properties and methods are functions of its type scope, compiled as symbols of their own.
            if (!d.node.is<ast::property_decl>() && !d.node.is<ast::fun_decl>() && !d.node.is<ast::field_decl>()
                && !d.node.is<ast::invalid_decl>() && !d.node.is<ast::test_decl>())
                unsupported(file, where, "a declaration in an enum");
            continue;
        }

        judge_attributes(file, d.attributes, {}, "an enum case");
        if (c->name.empty())
            continue;
        auto const name = text_of(file, c->name);

        auto is_duplicate = false;
        for (auto const& other : collected)
            is_duplicate = is_duplicate || other.name == name;
        if (is_duplicate)
        {
            report(diagnostic_kind::duplicate_declaration, file, c->name, name);
            continue;
        }

        if (!next_value.has_value() && !ast::is_valid(c->value))
        {
            unsupported(file, c->name, "an implicit case value past the last int");
            continue;
        }
        auto value = next_value.value_or(0);
        if (ast::is_valid(c->value))
        {
            auto const where_value = span_of(file, c->value);
            auto const text = text_of(file, where_value);
            auto const written
                = ast.at(c->value).node.is<ast::literal>() && classify_number(text) == number_class::plain_integer
                    ? parse_plain_integer(text)
                    : cc::optional<i32>();
            if (written.has_value())
                value = written.value();
            else if (auto const computed = compute_case_value(file, member, c->value); computed.has_value())
                value = computed.value();
        }
        // An implicit value follows the one before it, and `int` has no value after its last.
        if (value == 2147483647)
            next_value = cc::nullopt;
        else
            next_value = value + 1;

        collected.push_back({.name = cc::string(name), .value = value, .declaration = member});
    }

    auto const cases = ast::range_of<enum_case_info>{
        .first = u32(out.enum_cases.size()),
        .count = u32(collected.size()),
    };
    for (auto& c : collected)
        out.enum_cases.push_back(cc::move(c));

    auto const type = type_id(out.types.size());
    out.types.push_back({.kind = type_kind::enumeration, .symbol = id, .cases = cases});
    out.symbols.own(index_of(id)).type = type;
}

bool checker::is_shadowable_by(i32 file, ast::range_of<ast::attribute> attributes) const
{
    auto const* const a = find_attribute(file, attributes, "shadowable");
    if (a == nullptr)
        return true;
    auto const arguments = ast_of(file).at(a->arguments);
    return !(arguments.size() == 1 && ast::is_valid(arguments[0].value)
             && text_of(file, span_of(file, arguments[0].value)) == "false");
}

void checker::judge_shadowing(i32 file, cc::string_view name, source_span where)
{
    // CHK-220: a local or a parameter hides a module-level symbol of its name (CHK-54), unless that one says it may not.
    auto const* const found = seen_from(file, name);
    if (found == nullptr)
        return;
    for (auto const s : *found)
        if (!out.at(s).is_shadowable)
        {
            report(diagnostic_kind::shadows_unshadowable, file, where, cc::format("{} is @shadowable(false)", name));
            return;
        }
}

symbol_id checker::add_value_scope(i32 file, ast::decl_id decl, cc::string name)
{
    auto const scope = symbol_id(out.symbols.size());
    out.symbols.push_back({.file = file,
                           .declaration = decl,
                           .kind = symbol_kind::test,
                           .state = symbol_state::checked,
                           .name = cc::move(name),
                           .info = i32(out.functions.size())});
    out.functions.push_back({.symbol = scope,
                             .parameters = {.first = u32(out.parameters.size()), .count = 0},
                             .result = checked_module::error_type,
                             .bindings = {.first = u32(out.binding_lists.size()), .count = 0}});
    notes.push_back({});
    return scope;
}

cc::optional<i32> checker::compute_case_value(i32 file, ast::decl_id member, ast::expr_id value)
{
    auto const where = span_of(file, value);
    auto const& c = ast_of(file).at(member).node.as<ast::enum_case_decl>();
    auto const scope_symbol = add_value_scope(file, member, cc::format("case {}", text_of(file, c.name)));
    auto scope = function_scope{.function = scope_symbol, .file = file};
    auto const int_type = prelude_type(builtins::k_int);
    if (check_expected(scope, value, int_type, "a case value") == checked_module::error_type)
        return cc::nullopt;
    // an enum is one type for every compile, so a case cannot follow what a compile sets
    if (!options_reached(scope_symbol, symbol_id::none).empty())
    {
        unsupported(file, where, "a case value that reaches an option");
        return cc::nullopt;
    }
    auto e = evaluate_const(scope_symbol, file, value, int_type);
    if (!e.is_ok)
    {
        if (e.kind == diagnostic_kind::unsupported_yet)
            unsupported(file, where, e.detail);
        else
            report(e.kind, file, where, cc::format("case {} {}", text_of(file, c.name), e.detail));
        return cc::nullopt;
    }
    return i32(e.leaves[0].as_int());
}

void checker::compile_const(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const decl = out.at(id).declaration;
    auto const& ast = ast_of(file);
    auto const& d = ast.at(decl);
    auto const& c = d.node.as<ast::const_decl>();
    constexpr auto error_type = checked_module::error_type;

    cc::string_view const known[] = {"shadowable", "option"};
    judge_attributes(file, d.attributes, known, "a const");

    auto const fail = [&] { out.symbols.own(index_of(id)).state = symbol_state::failed; };
    if (!ast::is_valid(c.value))
    {
        unsupported(file, c.name, "a const without a value");
        return fail();
    }

    // Resolved once, since every arm below may need it and resolving reports a bad name.
    auto const written = ast::is_valid(c.type) ? resolve_value_type(file, c.type) : error_type;

    // CHK-219: a literal, an enum case or another const, which is all a value known before the program runs is yet.
    auto const& value = ast.at(c.value);
    auto const where = span_of(file, c.value);
    auto info = constant_info{.symbol = id};
    auto is_negated = false;
    auto literal = c.value;
    if (auto const* const call = value.node.try_as<ast::call>();
        call != nullptr && call->spelling == ast::call_spelling::prefix && sgl::is_valid(call->op)
        && text_of(file, file_of(file).at(call->op).where) == "-" && ast.at(call->arguments).size() == 1)
    {
        is_negated = true;
        literal = ast.at(call->arguments)[0].value;
    }

    // CHK-219: a written int, uint or float converts an unsuffixed literal by CHK-253, as a `let` of that type does.
    auto converted = number_of(file, literal);
    if (is_negated)
    {
        converted.integer = -converted.integer;
        converted.real = -converted.real;
        converted.single = -converted.single;
        converted.half ^= 0x8000u;
    }
    auto const is_int = written == prelude_type(builtins::k_int);
    auto const is_uint = written == prelude_type(builtins::k_uint);
    auto const is_float = written == prelude_type(builtins::k_float);
    auto const converts = (is_int || is_uint || is_float) && converted.is_number && holds(converted, written);
    if (ast::is_valid(literal) && ast.at(literal).node.is<ast::literal>())
        info.is_hex = is_hex_literal(text_of(file, span_of(file, literal)));

    // The value is checked and flattened as a test's body is, in a scope of its own that lists no binding (CHK-224),
    // so a call that needs one is refused as it is in a test.
    auto scope_symbol = symbol_id::none;
    auto const value_scope = [&]
    {
        if (!is_valid(scope_symbol))
            scope_symbol = add_value_scope(file, decl, cc::format("const {}", out.at(id).name));
        auto scope = function_scope{.function = scope_symbol, .file = file};
        // CHK-413: a function's own `const` reads the ones its body declared before it
        for (auto const& local : local_constants)
            if (local.symbol == id)
                scope.locals = local.visible;
        return scope;
    };
    auto const checked_value = [&]
    {
        auto scope = value_scope();
        return ast::is_valid(c.type) ? check_expected(scope, c.value, written) : check_expr(scope, c.value);
    };

    // CHK-219: any other value is computed once on the abstract machine, and stands for its result
    auto const compute = [&](type_id type) -> bool
    {
        if (type == error_type)
            return false;
        auto e = evaluate_const(value_scope().function, file, c.value, type);
        if (!e.is_ok)
        {
            if (e.kind == diagnostic_kind::unsupported_yet)
                unsupported(file, where, e.detail);
            else
                report(e.kind, file, where, cc::format("{} {}", out.at(id).name, e.detail));
            return false;
        }
        info.type = type;
        // CHK-355: a compile reaches what the value reaches wherever the const is named
        info.computed_options = options_reached(value_scope().function, symbol_id::none);
        // a scalar is the constant a literal makes, so an array length or a case label takes it as it takes one
        if (auto const* const record = out.builtin_type_of(type); record != nullptr && record->leaf_count == 1)
            switch (auto const leaf = e.leaves[0]; leaf.kind)
            {
            case value_kind::scalar_float:
                info.kind = constant_kind::real;
                info.real = f64(leaf.as_float());
                return true;
            case value_kind::scalar_int:
            case value_kind::scalar_uint:
                info.kind = constant_kind::integer;
                info.integer = leaf.as_int();
                info.is_unsigned = leaf.kind == value_kind::scalar_uint;
                return true;
            default:
                break;
            }
        if (out.at(type).kind == type_kind::enumeration && e.leaves.size() == 1)
        {
            auto const cases = out.at(out.at(type).cases);
            for (auto i = isize(0); i < cases.size(); ++i)
                if (cases[i].value == e.leaves[0].as_int())
                {
                    info.kind = constant_kind::enum_case;
                    info.case_index = i32(i);
                    return true;
                }
        }
        info.kind = constant_kind::composite;
        info.leaves = cc::move(e.leaves);
        return true;
    };
    if (converts)
    {
        if (is_float)
        {
            info.kind = constant_kind::real;
            // the float the literal rounds to once, as one written where the const is named is (CHK-253)
            info.real = converted.is_integer ? f64(converted.integer) : f64(converted.single);
        }
        else
        {
            info.kind = constant_kind::integer;
            info.is_unsigned = is_uint;
            info.integer = is_uint ? i32(u32(converted.integer)) : i32(converted.integer);
        }
        info.type = written;
    }
    else if (ast::is_valid(literal) && ast.at(literal).node.is<ast::literal>())
    {
        auto const text = text_of(file, span_of(file, literal));
        auto const number = classify_number(text);
        if (number == number_class::plain_integer && parse_plain_integer(text).has_value())
        {
            info.kind = constant_kind::integer;
            info.integer = is_negated ? -parse_plain_integer(text).value() : parse_plain_integer(text).value();
            info.type = type_of_builtin(builtins::k_int, file, where);
        }
        else if (number == number_class::plain_float && parse_plain_float(text).has_value())
        {
            info.kind = constant_kind::real;
            auto const single = f64(parse_plain_single(text).value());
            info.real = is_negated ? -single : single;
            info.type = type_of_builtin(builtins::k_float, file, where);
        }
        else if (auto const suffixed = number == number_class::suffixed ? split_suffix(text) : cc::nullopt;
                 suffixed.has_value() && suffixed.value().letter == 'u' && suffixed.value().width == 32)
        {
            // a uint is no negative number, and its value must fit 32 bits
            auto const value = classify_number(suffixed.value().body) == number_class::plain_integer
                                 ? parse_literal_integer(suffixed.value().body)
                                 : cc::optional<i64>();
            if (is_negated || !value.has_value() || value.value() < 0 || value.value() > 4294967295ll)
            {
                report(diagnostic_kind::type_mismatch, file, where,
                       cc::format("{}{} is no uint", is_negated ? "-" : "", text));
                return fail();
            }
            info.kind = constant_kind::integer;
            info.is_unsigned = true;
            info.integer = i32(u32(value.value()));
            info.type = type_of_builtin(builtins::k_uint, file, where);
        }
        else
        {
            unsupported(file, where, "a const whose literal is no plain int or float, and no uint");
            return fail();
        }
    }
    else if (auto const* const dot = value.node.try_as<ast::leading_dot>())
    {
        // `const f: pixel_format = .rgba16_float`: the written type is what the leading dot is resolved against
        auto const declared = written;
        if (declared == error_type)
        {
            // CHK-152: nothing else says which enum the case is of
            if (!ast::is_valid(c.type))
                unsupported(file, where, "a leading dot without the const's type: `const f: e = .a`");
            return fail();
        }
        if (out.at(declared).kind != type_kind::enumeration)
        {
            report(diagnostic_kind::unknown_member, file, where,
                   cc::format("{} is no enum, so it has no case to name with a leading dot", out.name_of(declared)));
            return fail();
        }
        auto const name = text_of(file, dot->name);
        auto const cases = out.at(out.at(declared).cases);
        for (auto i = isize(0); i < cases.size(); ++i)
            if (cases[i].name == name)
                info = {.symbol = id, .type = declared, .kind = constant_kind::enum_case, .case_index = i32(i)};
        if (info.kind != constant_kind::enum_case)
        {
            report(diagnostic_kind::unknown_member, file, where,
                   cc::format("the enum {} has no case {}", out.name_of(declared), name));
            return fail();
        }
        set_target(file, c.value,
                   {.kind = target_kind::enum_case, .symbol = out.at(declared).symbol, .index = info.case_index});
    }
    else if (value.node.is<ast::member>() || value.node.is<ast::name>())
    {
        auto scope = value_scope();
        auto const type = check_expr(scope, c.value);
        if (type == error_type)
            return fail();
        auto const& target = tables_of(file).target_at(c.value);
        if (target.kind == target_kind::enum_case)
        {
            info.kind = constant_kind::enum_case;
            info.case_index = target.index;
            info.type = type;
        }
        else if (target.kind == target_kind::symbol && out.at(target.symbol).kind == symbol_kind::constant)
        {
            // CHK-426: what a compile stands for is no one value a const could hold
            if (auto const& named = out.at(target.symbol); is_target_constant(target.symbol))
            {
                report(diagnostic_kind::invalid_constant_argument, file, where,
                       cc::format("{} reads {}, which each compile stands for once a body is inlined, while a const "
                                  "is computed once for every compile; a function that returns it is inlined where "
                                  "it is called",
                                  out.at(id).name, named.name));
                return fail();
            }
            info = out.constants[out.at(target.symbol).info];
            info.symbol = id;
        }
        else if (!compute(type))
            return fail();
    }
    else if (!compute(checked_value()))
        return fail();
    if (info.type == error_type)
        return fail();

    if (ast::is_valid(c.type))
    {
        auto const declared = written;
        if (declared != error_type && declared != info.type)
        {
            tell_apart(report(diagnostic_kind::type_mismatch, file, where,
                              cc::format("expected {}, got {}", out.name_of(declared), out.name_of(info.type))),
                       declared, info.type);
            return fail();
        }
    }

    // CHK-353: an option is a scalar or an enum case, and the compile may give it another value of its type
    if (find_attribute(file, d.attributes, "option") != nullptr)
    {
        if (info.kind == constant_kind::composite)
        {
            unsupported(file, c.name, "an option of this type; an option is a bool, a scalar or an enum case");
            return fail();
        }
        // CHK-519: a default that names another option follows the value this compile gives it, so this one reaches it
        if (is_valid(info.option))
            info.computed_options.push_back(info.option);
        info.option = id;
        apply_option_value(id, info);
    }

    set_type(file, c.value, info.type);
    out.symbols.own(index_of(id)).type = info.type;
    out.symbols.own(index_of(id)).info = i32(out.constants.size());
    out.constants.push_back(info);
}

void checker::compile_binding(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const decl = out.at(id).declaration;
    auto const& d = ast_of(file).at(decl);
    auto const& b = d.node.as<ast::binding_decl>();

    cc::string_view const known[] = {"inline", "workgroup", "shadowable", "no_padding", "padding", "internal"};
    judge_attributes(file, d.attributes, known, "a binding");
    auto const is_workgroup = find_attribute(file, d.attributes, "workgroup") != nullptr;
    auto const* const padded = find_attribute(file, d.attributes, "padding");
    auto binding_padding = padding_of(file, padded);
    if (padded != nullptr && binding_padding == padding_kind::every_element)
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, padded->name,
               "@padding(.every_element) starts each element of one array on a row, so it stands on the array member");
        binding_padding = padding_kind::natural;
    }
    else if (padded != nullptr && is_workgroup)
    {
        report(diagnostic_kind::invalid_attribute_arguments, file, padded->name,
               "@padding places memory a host fills, and @workgroup memory has none a host sees");
        binding_padding = padding_kind::natural;
    }

    if (ast::is_valid(b.composition))
    {
        unsupported(file, span_of(file, b.composition), "a binding composition");
        out.symbols.own(index_of(id)).state = symbol_state::failed;
        return;
    }

    // CHK-260: its own `require` lines grant its members what their file does not.
    auto declared = feature_set();
    for (auto const member : ast_of(file).at(b.members))
        if (auto const* const r = ast_of(file).at(member).node.try_as<ast::require_decl>())
        {
            judge_attributes(file, ast_of(file).at(member).attributes, {}, "a require");
            declared |= read_require(file, *r, require_scope::binding, id);
        }

    // `compile` restores whatever grant was in effect around this binding.
    auto used = feature_set();
    granted = declared;
    used_features = &used;
    auto const members = compile_members(file, b.members, false, false, false, is_workgroup);
    granted = {};
    used_features = nullptr;

    auto const is_inline = find_attribute(file, d.attributes, "inline") != nullptr;
    if (is_inline && is_workgroup)
        report(diagnostic_kind::invalid_attribute_arguments, file, find_attribute(file, d.attributes, "workgroup")->name,
               "a binding is @inline constants or @workgroup memory, never both");
    // CHK-292: workgroup memory has no host layout for @no_padding to guard
    if (auto const* const no_padding = find_attribute(file, d.attributes, "no_padding");
        no_padding != nullptr && is_workgroup)
        report(diagnostic_kind::invalid_attribute_arguments, file, no_padding->name,
               "@no_padding guards a constant block's layout, and @workgroup memory has none a host sees");
    // CHK-532: a buffer of builtins strides past its host type only where the binding or the member says so
    if (!is_workgroup && padded == nullptr)
        for (auto const& m : out.at(members))
        {
            if (m.type == checked_module::error_type || !ast::is_valid(m.field))
                continue;
            auto const& field = ast_of(file).at(m.field);
            if (find_attribute(file, field.attributes, "padding") != nullptr)
                continue;
            auto held = m.type;
            while (is_valid(held) && out.builtin_type_of(held) == nullptr && out.at(held).kind == type_kind::array)
                held = out.at(held).element;
            if (!is_valid(held) || out.builtin_type_of(held) != nullptr || out.at(held).kind != type_kind::buffer)
                continue;
            if (auto const strides = builtin_strides_of(out.at(held).element); strides.natural != strides.host)
                report(diagnostic_kind::padding_not_stated, file, span_of(file, field.type),
                       cc::format("buffer[{}] strides by {} bytes, where the host's {} takes {}: "
                                  "`@padding(.natural)` keeps {}, and `@padding(.none)` strides by {}",
                                  out.name_of(out.at(held).element), strides.natural, out.name_of(out.at(held).element),
                                  strides.host, strides.natural, strides.host));
        }

    // CHK-293: WebGPU's default limit, and vulkan's required minimum, is what every target has
    if (is_workgroup)
    {
        auto total = 0;
        for (auto const& m : out.at(members))
            if (m.type != checked_module::error_type)
                total += workgroup_size_of(m.type);
        if (total > k_portable_workgroup_bytes)
            report(diagnostic_kind::invalid_attribute_arguments, file,
                   find_attribute(file, d.attributes, "workgroup")->name,
                   cc::format("{} holds {} bytes, and a workgroup has {} on every target", out.at(id).name, total,
                              k_portable_workgroup_bytes));
    }
    // CHK-205: an `@inline` binding holds constants only, so a static sampler in one has nowhere to go.
    if (is_inline)
        for (auto const member : ast_of(file).at(b.members))
            if (auto const* const smp = ast_of(file).at(member).node.try_as<ast::sampler_decl>())
                report(diagnostic_kind::wrong_kind_of_name, file, smp->name,
                       "an @inline binding holds constants only, and a sampler is none");
    // CHK-539: an `@inline` binding is one block sg sets, and a constant buffer of its own is a slot no group has there
    if (is_inline)
        for (auto const& m : out.at(members))
            if (m.is_constants_buffer)
                report(diagnostic_kind::wrong_kind_of_name, file, span_of(file, ast_of(file).at(m.field).type),
                       "an @inline binding is one block of constants, and `constants[T]` is a constant buffer of its "
                       "own; a plain member holds the value there");
    // CHK-387: an `@inline` binding is a vulkan push constant, where a 16-bit member needs a bit of its own, and a
    // 64-bit one is a layout no test has shown yet
    if (is_inline)
        for (auto const& m : out.at(members))
            for (auto const bits : {16, 64})
                if (auto const path = sized_value_path(m.type, bits); !path.empty())
                    unsupported(file, span_of(file, ast_of(file).at(m.field).type),
                                cc::format("a {}-bit value in an @inline binding, in {}.{}{}", bits, out.at(id).name,
                                           m.name, path));
    // CHK-510: a 64-bit atomic in workgroup memory needs a feature of its own, which every API makes optional
    if (is_workgroup)
        for (auto const& m : out.at(members))
        {
            auto element = m.type;
            while (is_valid(element) && element != checked_module::error_type && out.builtin_type_of(element) == nullptr
                   && out.at(element).kind == type_kind::array)
                element = out.at(element).element;
            if (!is_valid(element) || element == checked_module::error_type || out.builtin_type_of(element) != nullptr
                || out.at(element).kind != type_kind::atomic)
                continue;
            if (auto const* const record = out.builtin_type_of(out.at(element).element);
                record != nullptr && is_64_bit(record->leaf_kind))
            {
                judge_feature(file, span_of(file, ast_of(file).at(m.field).type), "a 64-bit atomic in workgroup memory",
                              feature::shader_shared_int64_atomics);
                judge_feature(file, span_of(file, ast_of(file).at(m.field).type), "a 64-bit atomic in workgroup memory",
                              feature::shader_int64_atomics);
            }
        }
    // CHK-453: a 64-bit three- or four-vector is wider than a 16-byte row, which a constant block lays no vector across
    if (!is_workgroup)
        for (auto const& m : out.at(members))
            if (m.type != checked_module::error_type && !out.takes_slots(m.type))
                if (auto const path = wide_vector_path(m.type); !path.empty())
                    unsupported(file, span_of(file, ast_of(file).at(m.field).type),
                                cc::format("a 64-bit vector wider than a 16-byte row in a constant block, in {}.{}{}",
                                           out.at(id).name, m.name, path));
    out.symbols.own(index_of(id)).info = i32(out.bindings.size());
    out.bindings.push_back({
        .symbol = id,
        .is_inline = is_inline,
        .is_workgroup = is_workgroup,
        .is_no_padding = find_attribute(file, d.attributes, "no_padding") != nullptr,
        .padding = binding_padding,
        .members = members,
        .declared = declared,
        .required = declared | used,
    });
}

// ---- functions ------------------------------------------------------------------------------------------------------

cc::vector<symbol_id> checker::binding_list_of(i32 file, ast::range_of<ast::argument> entries, bool& is_failed)
{
    auto const& ast = ast_of(file);
    auto bindings = cc::vector<symbol_id>();
    for (auto const& entry : ast.at(entries))
    {
        auto const where = span_of(file, entry.form);
        auto const* const n = ast::is_valid(entry.value) ? ast.at(entry.value).node.try_as<ast::name>() : nullptr;
        // CHK-42: a binding's name, bare or of a module (CHK-348)
        auto const* const m = ast::is_valid(entry.value) ? ast.at(entry.value).node.try_as<ast::member>() : nullptr;
        auto const is_named = n != nullptr || (m != nullptr && module_named(file, m->object, nullptr) >= 0);
        if (!is_named || !entry.name.empty() || entry.is_splat || !entry.attributes.empty())
        {
            // an `invalid` entry was reported by the AST pass
            if (!ast::is_valid(entry.value) || !ast.at(entry.value).node.is<ast::invalid_expr>())
                unsupported(file, where, "a binding entry that is not a binding's name");
            is_failed = true;
            continue;
        }

        auto const text = text_of(file, span_of(file, entry.value));
        auto const* const found = symbols_named(file, entry.value, nullptr);
        if (found == nullptr)
        {
            report(diagnostic_kind::unknown_name, file, where, text);
            is_failed = true;
            continue;
        }
        auto const binding = found->front();
        set_target(file, entry.value, {.kind = target_kind::symbol, .symbol = binding});
        if (out.at(binding).kind == symbol_kind::binding)
        {
            // CHK-351: one binding listed twice, by any two spellings, is one group bound twice
            auto is_listed = false;
            for (auto const other : bindings)
                is_listed = is_listed || other == binding;
            if (is_listed)
            {
                report(diagnostic_kind::duplicate_declaration, file, where,
                       cc::format("{} is listed already", out.at(binding).name));
                is_failed = true;
            }
            else if (demand(binding, file, where) == symbol_state::checked)
                bindings.push_back(binding);
            else
                is_failed = true;
        }
        else
        {
            report(diagnostic_kind::wrong_kind_of_name, file, where, cc::format("{} is no binding", text));
            is_failed = true;
        }
    }
    return bindings;
}

type_id checker::declare_type_parameter(i32 file, ast::field const& p, symbol_id owner, bool& is_failed)
{
    // a bare `T` is `T: type`, and `n: int` a value parameter, which the body reads as a constant
    auto value_type = type_id::none;
    if (ast::is_valid(p.type) && text_of(file, span_of(file, p.type)) != "type")
    {
        value_type = resolve_value_type(file, p.type);
        auto const name = out.name_of(value_type);
        if (value_type != checked_module::error_type && name != "int" && name != "uint" && name != "bool"
            && name != "float" && out.at(value_type).kind != type_kind::enumeration)
        {
            unsupported(file, span_of(file, p.type),
                        cc::format("a value parameter of {}, where int, uint, bool, float and enums are carried", name));
            is_failed = true;
        }
    }
    if (!p.attributes.empty())
    {
        // still declared, so a mention of it is no second diagnostic
        unsupported(file, span_of(file, p.form), "a type parameter with an attribute");
        is_failed = true;
    }
    auto const parameter = new_type_parameter(text_of(file, p.name), owner);
    if (is_valid(value_type) && value_type != checked_module::error_type)
        out.types.own(index_of(parameter)).element = value_type;
    // CHK-338: a default is a type or a constant of the parameter's kind, which may name a parameter before it
    if (ast::is_valid(p.default_value))
    {
        auto const fallback = type_argument_of(file, p.default_value, nullptr, parameter);
        if (fallback == checked_module::error_type)
            is_failed = true;
        else
            out.types.own(index_of(parameter)).generic = fallback;
    }
    return parameter;
}

void checker::compile_function(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const decl = out.at(id).declaration;
    auto const& ast = ast_of(file);
    auto const& d = ast.at(decl);
    auto const& f = d.node.as<ast::fun_decl>();
    auto is_failed = false;

    // An entry point's attributes may be pipeline settings, which every pipeline it is a stage of starts from.
    auto const is_raster_entry = find_attribute(file, d.attributes, "vertex") != nullptr
                              || find_attribute(file, d.attributes, "pixel") != nullptr;
    // CHK-326: a ray-tracing stage is an attribute of its name, and an entry point has one
    auto ray_stage = stage::none;
    auto ray_stages = 0;
    for (auto i = u8(stage::raygen); i <= u8(stage::callable); ++i)
        if (find_attribute(file, d.attributes, stage_name(stage(i))) != nullptr)
        {
            ray_stage = stage(i);
            ++ray_stages;
        }
    cc::string_view const known[] = {"raygen",
                                     "miss",
                                     "closest_hit",
                                     "any_hit",
                                     "intersection",
                                     "callable",
                                     "builtin",
                                     "pure",
                                     "barrier",
                                     "subgroup",
                                     "derivatives",
                                     "operator",
                                     "vertex",
                                     "pixel",
                                     "compute",
                                     "preferred_subgroup_size",
                                     "early_depth_test",
                                     "float",
                                     "geometry",
                                     "tessellation_control",
                                     "tessellation_evaluation",
                                     "mesh",
                                     "task",
                                     "stages",
                                     "shadowable",
                                     "expect",
                                     "allow",
                                     "internal",
                                     "forward",
                                     "backward"};
    judge_attributes(file, d.attributes, known, "a function",
                     is_raster_entry ? setting_scope::description : setting_scope::none);
    auto const* const geometry = find_attribute(file, d.attributes, "geometry");
    auto const* const control = find_attribute(file, d.attributes, "tessellation_control");
    auto const is_evaluation = find_attribute(file, d.attributes, "tessellation_evaluation") != nullptr;
    auto const* const mesh = find_attribute(file, d.attributes, "mesh");
    auto const* const task = find_attribute(file, d.attributes, "task");
    read_footprint_pin(id, file, d.attributes,
                       is_raster_entry || find_attribute(file, d.attributes, "compute") != nullptr || geometry != nullptr
                           || control != nullptr || is_evaluation || mesh != nullptr || task != nullptr);

    // CHK-338: a function's type parameters name what its signature and its body may mention and know nothing of
    auto type_parameters = cc::vector<type_id>();
    for (auto const& p : ast.at(f.type_parameters))
    {
        auto const parameter = declare_type_parameter(file, p, id, is_failed);
        type_parameters.push_back(parameter);
        type_parameter_names.push_back({text_of(file, p.name), parameter});
    }
    // CHK-339: a function of a generic struct's type scope is generic over the struct's parameters, which it may name
    if (is_valid(out.at(id).owner))
        if (auto const owner = receiver_of(id); owner != checked_module::error_type && out.at(owner).is_template)
            for (auto const parameter : cc::vector<type_id>::create_copy_of(out.at(out.at(owner).arguments)))
            {
                type_parameters.push_back(parameter);
                type_parameter_names.push_back({out.at(parameter).spelled, parameter});
            }
    if (!type_parameters.empty()
        && (is_raster_entry || ray_stage != stage::none || geometry != nullptr || control != nullptr || is_evaluation
            || mesh != nullptr || task != nullptr || find_attribute(file, d.attributes, "compute") != nullptr))
    {
        report(diagnostic_kind::wrong_kind_of_name, file, f.name,
               "an entry point is no generic function: the GPU hands it values of known types");
        is_failed = true;
    }
    // CHK-234: `self` is the receiver of a method, a parameter of its type; `mut self` waits for places (CHK-134)
    auto receiver = checked_module::error_type;
    if (f.receiver == ast::receiver_kind::mut_self)
    {
        unsupported(file, f.name, "mut self");
        is_failed = true;
    }
    else if (f.receiver == ast::receiver_kind::self && out.at(id).role != function_role::method)
    {
        report(diagnostic_kind::wrong_kind_of_name, file, f.name,
               "self is the receiver of a method, and this function belongs to no type");
        is_failed = true;
    }
    else if (f.receiver == ast::receiver_kind::self)
        receiver = receiver_of(id);

    auto const is_builtin = find_attribute(file, d.attributes, "builtin") != nullptr;
    auto parameters = cc::vector<parameter>();
    for (auto const& p : ast.at(f.parameters))
    {
        auto const name = text_of(file, p.name);
        // CHK-271: a stage input is a parameter its attribute marks, one attribute per input
        auto input = stage_input::none;
        if (!p.attributes.empty())
        {
            cc::string_view known_on_parameter[24] = {};
            auto known_count = isize(0);
            for (auto const& candidate : stage_inputs())
                known_on_parameter[known_count++] = candidate.name;
            known_on_parameter[known_count++] = "no_diff";
            judge_attributes(file, p.attributes, cc::span<cc::string_view const>(known_on_parameter, known_count),
                             "a parameter");
            for (auto const& candidate : stage_inputs())
                if (find_attribute(file, p.attributes, candidate.name) != nullptr)
                {
                    if (input != stage_input::none)
                    {
                        report(diagnostic_kind::invalid_attribute_arguments, file, p.name,
                               cc::format("{} is marked as two stage inputs; a parameter is one", name));
                        is_failed = true;
                    }
                    input = candidate.input;
                }
        }
        // `mut self` was reported as itself; a mut parameter is spelled on its type (CHK-315)
        if (p.is_mut && f.receiver != ast::receiver_kind::mut_self)
            report(diagnostic_kind::unexpected_keyword, file, p.name,
                   cc::format("`mut {0}: T` is spelled `{0}: mut T`", name));

        for (auto const& other : parameters)
            if (other.name == name && name != "_")
            {
                report(diagnostic_kind::duplicate_declaration, file, p.name, name);
                is_failed = true;
            }

        // CHK-206: a builtin alone may take a resource, and its parameter is then a pattern of one (CHK-207).
        auto type = checked_module::error_type;
        auto cases = u32(0);
        auto const is_receiver = f.receiver != ast::receiver_kind::none && &p == &ast.at(f.parameters).front();
        // CHK-315: `p: mut T` over a value type is the caller's place; over a resource or a stream `mut` is its access
        auto is_mut_parameter = false;
        allows_function_type = !is_builtin && geometry == nullptr && mesh == nullptr;
        // CHK-366: a function of the program takes a texture, an image or a sampler, which inlining substitutes
        auto const is_entry = is_raster_entry || ray_stage != stage::none || geometry != nullptr || control != nullptr
                           || is_evaluation || mesh != nullptr || task != nullptr
                           || find_attribute(file, d.attributes, "compute") != nullptr;
        auto const takes_resources = !is_builtin && !is_entry && !is_prelude_file(file);
        // `mut image_2d[…]`, `mut buffer[…]` and `mut bytes` are the access of a resource, and no place
        auto const names_resource = [&](ast::expr_id t)
        {
            if (auto const* const n = ast.at(t).node.try_as<ast::name>())
                return text_of(file, n->where) == "bytes";
            auto const* const i = ast.at(t).node.try_as<ast::index>();
            auto const* const n = i != nullptr ? ast.at(i->object).node.try_as<ast::name>() : nullptr;
            return n != nullptr && (text_of(file, n->where).starts_with("image_") || text_of(file, n->where) == "buffer");
        };
        if (auto const* const q = ast::is_valid(p.type) ? ast.at(p.type).node.try_as<ast::qualified_type>() : nullptr;
            q != nullptr && q->access == ast::type_access::read_write && !is_builtin && geometry == nullptr
            && mesh == nullptr && !(takes_resources && names_resource(q->type)))
        {
            is_mut_parameter = true;
            // a function is no place, so a function type is not the whole type here (CHK-317)
            allows_function_type = false;
            type = resolve_value_type(file, q->type, nullptr, false, true);
            set_type(file, p.type, type);
            // what a stage takes the GPU hands it, and nothing hands an entry point a place
            if (is_raster_entry || find_attribute(file, d.attributes, "compute") != nullptr || control != nullptr
                || is_evaluation)
            {
                report(diagnostic_kind::wrong_kind_of_name, file, p.name,
                       cc::format(
                           "{} is a parameter of an entry point, which the GPU fills and no caller hands a place", name));
                is_failed = true;
            }
            // CHK-316: the argument marked `mut` is the one thing that fills it
            if (ast::is_valid(p.default_value))
            {
                report(diagnostic_kind::default_not_allowed_here, file, span_of(file, p.default_value),
                       cc::format("{} is a mut parameter, which only a caller's place fills", name));
                is_failed = true;
            }
        }
        // CHK-302: a geometry stage's stream is a parameter of its entry point, and of no other function
        else if (ast::is_valid(p.type))
        {
            // CHK-541: `m: material.glass` takes a value of those cases alone
            accepts_cases = is_builtin ? nullptr : &cases;
            // CHK-324: a function of the prelude may take a resource, which inlining substitutes as its argument
            type = is_builtin ? resolve_pattern_type(file, p.type)
                 : geometry != nullptr || mesh != nullptr || is_prelude_file(file)
                     ? resolve_type(file, p.type)
                     : resolve_value_type(file, p.type, nullptr, takes_resources);
            accepts_cases = nullptr;
        }
        else if (is_receiver)
        {
            type = receiver;
            // CHK-552: a method a case's block declares takes a value of that case
            cases = receiver_cases_of(id);
        }
        else
            report(diagnostic_kind::missing_type, file, span_of(file, p.form), name);
        allows_function_type = false;
        is_failed = is_failed || type == checked_module::error_type;

        auto const index = isize(&p - ast.fields.data());
        parameters.push_back({.name = name,
                              .type = type,
                              .field = ast::field_id(index),
                              .has_default = ast::is_valid(p.default_value),
                              .is_named_only = p.is_named_only,
                              .input = input,
                              .is_mut = is_mut_parameter,
                              .cases = cases});
    }

    auto bindings = binding_list_of(file, f.bindings, is_failed);

    // Without `-> T` a block body returns `void`, and an arrow body returns what its expression is.
    auto result = checked_module::void_type;
    auto result_cases = u32(0);
    auto const infers_result = !ast::is_valid(f.return_type) && f.body.kind == ast::body_kind::arrow;
    if (ast::is_valid(f.return_type))
    {
        // CHK-418: a pixel stage's one color value carries its target's settings, as a member of a @pixel struct does
        allows_type_attributes = find_attribute(file, d.attributes, "pixel") != nullptr;
        accepts_cases = &result_cases;
        result = resolve_value_type(file, f.return_type);
        accepts_cases = nullptr;
        allows_type_attributes = false;
    }
    else if (infers_result)
        result = checked_module::error_type;
    is_failed = is_failed || (result == checked_module::error_type && !infers_result);

    type_parameter_names.resize_down_to(type_parameter_names.size() - type_parameters.size());

    auto const has_body = f.body.kind != ast::body_kind::none;
    if (find_attribute(file, d.attributes, "builtin") != nullptr)
    {
        // The record is the overload: the name, the parameter types and the named-only names together, as the registry read
        // them from its own text.
        auto types = cc::vector<cc::string_view>();
        auto named_only = cc::vector<cc::string_view>();
        auto is_silent = false;
        for (auto const& p : parameters)
        {
            is_silent = is_silent || p.type == checked_module::error_type;
            types.push_back(out.name_of(p.type));
            named_only.push_back(p.is_named_only ? cc::string_view(p.name) : cc::string_view());
        }
        auto const intrinsic = builtins.find_function(out.at(id).name, types, named_only);
        if (is_valid(intrinsic))
            out.symbols.own(index_of(id)).intrinsic = intrinsic;
        else
        {
            // a parameter type that did not resolve was reported, and it is why no record fits
            if (!is_silent)
            {
                auto text = cc::vector<type_id>();
                for (auto const& p : parameters)
                    text.push_back(p.type);
                report(diagnostic_kind::unknown_builtin, file, f.name,
                       builtins.has_function_named(out.at(id).name) ? signature_text(out.at(id).name, text)
                                                                    : cc::string(out.at(id).name));
            }
            is_failed = true;
        }
        if (has_body)
            unsupported(file, span_of(file, f.body.form), "a @builtin function with a body");
    }
    else if (!has_body)
    {
        report(diagnostic_kind::expected_body, file, f.name, out.at(id).name);
        is_failed = true;
    }

    auto const is_vertex = find_attribute(file, d.attributes, "vertex") != nullptr;
    auto const is_pixel = find_attribute(file, d.attributes, "pixel") != nullptr;
    auto const* const compute = find_attribute(file, d.attributes, "compute");
    auto const mesh_limits = mesh != nullptr ? mesh_of(file, *mesh) : mesh_shape();
    auto const task_limits = task != nullptr ? task_of(file, *task) : task_shape();
    // CHK-520: a bare `@compute` leaves its size to the compile, which flattening chooses from the body's indexing
    auto const is_auto_workgroup
        = compute != nullptr && task == nullptr && mesh == nullptr && ast_of(file).at(compute->arguments).empty();
    auto const workgroup = mesh != nullptr   ? mesh_limits.workgroup
                         : task != nullptr   ? task_limits.workgroup
                         : is_auto_workgroup ? cc::fixed_array<i32, 3>{64, 1, 1}
                                             : workgroup_of(file, compute);
    auto const preferred_subgroup_size = preferred_subgroup_size_of(
        file, find_attribute(file, d.attributes, "preferred_subgroup_size"), compute != nullptr);
    auto const is_early_depth_test = early_depth_test_of(file, find_attribute(file, d.attributes, "early_depth_test"),
                                                         is_pixel && ray_stage == stage::none, result);
    auto const max_vertices = geometry != nullptr ? max_vertices_of(file, *geometry) : mesh_limits.vertices;
    auto const tessellation = control != nullptr ? tessellation_of(file, *control) : tessellation_mode();

    out.symbols.own(index_of(id)).info = i32(out.functions.size());
    out.functions.push_back({
        .symbol = id,
        .parameters = {.first = u32(out.parameters.size()), .count = u32(parameters.size())},
        .result = result,
        .result_cases = result_cases,
        .bindings = {.first = u32(out.binding_lists.size()), .count = u32(bindings.size())},
        .entry_stage = ray_stage != stage::none
                         ? ray_stage
                         : stage_of(is_vertex, is_pixel, compute != nullptr, geometry != nullptr, control != nullptr,
                                    is_evaluation, mesh != nullptr, task != nullptr),
        .workgroup = {workgroup[0], workgroup[1], workgroup[2]},
        .is_auto_workgroup = is_auto_workgroup,
        .preferred_subgroup_size = preferred_subgroup_size,
        .is_early_depth_test = is_early_depth_test,
        .is_pure = find_attribute(file, d.attributes, "pure") != nullptr,
        .is_barrier = find_attribute(file, d.attributes, "barrier") != nullptr,
        .is_subgroup_operation = find_attribute(file, d.attributes, "subgroup") != nullptr,
        .uses_derivatives = find_attribute(file, d.attributes, "derivatives") != nullptr,
        .float_guarantee = float_level_of(file, find_attribute(file, d.attributes, "float")),
        .max_vertices = max_vertices,
        .max_primitives = mesh_limits.triangles,
        .is_line_mesh = mesh_limits.is_lines,
        .max_meshes = task_limits.meshes,
        .partitioning = tessellation.partitioning,
        .is_clockwise = tessellation.is_clockwise,
        .max_factor = tessellation.max_factor,
        .stages = stages_of(file, find_attribute(file, d.attributes, "stages")),
        .type_parameters = {.first = u32(out.type_lists.size()), .count = u32(type_parameters.size())},
    });
    out.parameters.push_back_range(parameters);
    out.binding_lists.push_back_range(bindings);
    out.type_lists.push_back_range(type_parameters);
    notes.push_back({.infers_result = infers_result});

    // The body is part of what a caller needs here, so it is checked now, while the symbol is still in compilation.
    // Whoever demands this function from inside that body meets `in_compilation`, which is the dependency cycle.
    // A signature that failed has no body check at all, like every other failed function.
    if (infers_result)
    {
        if (!is_failed)
            check_body(id);
        // a generic's result is each instance's, which its generic pass need not know (CHK-338)
        is_failed = is_failed
                 || (out.functions[out.at(id).info].result == checked_module::error_type && type_parameters.empty());
    }

    auto const stages = i32(is_vertex) + i32(is_pixel) + i32(compute != nullptr) + i32(geometry != nullptr)
                      + i32(control != nullptr) + i32(is_evaluation) + i32(mesh != nullptr) + i32(task != nullptr)
                      + ray_stages;
    if (stages > 1)
        report(diagnostic_kind::invalid_entry_point, file, f.name, "an entry point has one stage");
    else if (!is_failed && stages == 1)
        judge_entry_point(id);

    if (is_failed)
        out.symbols.own(index_of(id)).state = symbol_state::failed;
}

void checker::compile_constructor(symbol_id id)
{
    auto const structure = out.at(id).owner;
    auto const file = out.at(id).file;
    auto const where = ast_of(file).at(out.at(structure).declaration).node.as<ast::struct_decl>().name;
    auto const is_checked = demand(structure, file, where) == symbol_state::checked;

    auto parameters = cc::vector<parameter>();
    auto result = checked_module::error_type;
    if (is_checked)
    {
        result = out.at(structure).type;
        for (auto const& m : out.at(out.at(result).members))
        {
            auto const& f = ast_of(file).at(m.field);
            parameters.push_back({.name = m.name,
                                  .type = m.type,
                                  .field = m.field,
                                  .has_default = ast::is_valid(f.default_value),
                                  .is_named_only = f.is_named_only});
        }
    }

    out.symbols.own(index_of(id)).info = i32(out.functions.size());
    out.functions.push_back({
        .symbol = id,
        .parameters = {.first = u32(out.parameters.size()), .count = u32(parameters.size())},
        .result = result,
        .is_pure = true,
    });
    out.parameters.push_back_range(parameters);
    // A construction has no body of its own, so there is nothing to check and nothing to inline.
    notes.push_back({.is_body_checked = true, .is_body_sound = true});
    if (!is_checked)
        out.symbols.own(index_of(id)).state = symbol_state::failed;
}

type_id checker::receiver_of(symbol_id id)
{
    auto const owner = out.at(id).owner;
    if (!is_valid(owner))
        return checked_module::error_type;
    auto const& o = out.at(owner);
    auto const& decl = ast_of(o.file).at(o.declaration).node;
    auto const* const s = decl.try_as<ast::struct_decl>();
    auto const where = s != nullptr ? s->name : decl.as<ast::enum_decl>().name;
    if (demand(owner, o.file, where) != symbol_state::checked)
        return checked_module::error_type;
    return out.at(owner).type;
}

void checker::compile_property(symbol_id id)
{
    auto const file = out.at(id).file;
    auto const& d = ast_of(file).at(out.at(id).declaration);
    auto const& p = d.node.as<ast::property_decl>();
    judge_attributes(file, d.attributes, {}, "a property");

    // CHK-236: one parameter, `self`, which nobody writes
    auto const self = receiver_of(id);
    auto is_failed = self == checked_module::error_type;
    auto const infers_result = !ast::is_valid(p.return_type);
    auto result = infers_result ? checked_module::error_type : resolve_value_type(file, p.return_type);
    is_failed = is_failed || (!infers_result && result == checked_module::error_type);
    // a member line without a body does not parse as a property, so this is an extension's
    if (p.body.kind == ast::body_kind::none)
    {
        report(diagnostic_kind::expected_body, file, p.name, out.at(id).name);
        is_failed = true;
    }

    // CHK-552: a property a case's block declares reads a value of that case
    auto const parameters = cc::vector<parameter>{{.name = "self", .type = self, .cases = receiver_cases_of(id)}};
    out.symbols.own(index_of(id)).info = i32(out.functions.size());
    out.functions.push_back({
        .symbol = id,
        .parameters = {.first = u32(out.parameters.size()), .count = u32(parameters.size())},
        .result = result,
    });
    out.parameters.push_back_range(parameters);
    notes.push_back({.infers_result = infers_result});

    // Its value is its result, so a property without `-> T` is checked now, as an arrow body without one is.
    if (infers_result)
    {
        if (!is_failed)
            check_body(id);
        is_failed = is_failed || out.functions[out.at(id).info].result == checked_module::error_type;
    }
    if (is_failed)
        out.symbols.own(index_of(id)).state = symbol_state::failed;
}

bool checker::is_color_value(type_id type) const
{
    auto const* const record = out.builtin_type_of(type);
    if (record == nullptr)
        return false;
    for (auto const family : {"float", "half", "int", "uint"})
        for (auto const width : {"", "2", "3", "4"})
            if (record->name == cc::format("{}{}", family, width))
                return true;
    return false;
}

bool checker::is_printable(type_id type) const
{
    if (out.at(type).kind == type_kind::enumeration)
        return true;
    auto const* const record = out.builtin_type_of(type);
    if (record == nullptr)
        return false;
    for (auto const family : {"float", "half", "int", "uint", "bool"})
        for (auto const width : {"", "2", "3", "4"})
            if (record->name == cc::format("{}{}", family, width))
                return true;
    return false;
}

type_id checker::pixel_targets_of(symbol_id entry, type_id color)
{
    // a name no symbol of the module has, so the struct the emitter writes clashes with nothing
    auto name = cc::format("{}_target", out.at(entry).name);
    for (auto n = 2;; ++n)
    {
        auto is_taken = false;
        for (auto const& s : out.symbols)
            is_taken = is_taken || (s.name == name && out.is_reached_file(s.file));
        if (!is_taken)
            break;
        name = cc::format("{}_target{}", out.at(entry).name, n);
    }
    auto const symbol = symbol_id(out.symbols.size());
    auto const type = type_id(out.types.size());
    out.symbols.push_back({.file = out.at(entry).file,
                           .declaration = out.at(entry).declaration,
                           .kind = symbol_kind::structure,
                           .state = symbol_state::checked,
                           .name = name,
                           .type = type});
    auto const members = ast::range_of<member_info>{.first = u32(out.members.size()), .count = 1};
    out.members.push_back({.name = "color", .type = color});
    out.types.push_back({.kind = type_kind::structure, .symbol = symbol, .members = members, .edge = stage::pixel});
    return type;
}

void checker::judge_entry_point(symbol_id id)
{
    // `s` dangles once pixel_targets_of mints a symbol, so what is read after it is copied out here
    auto const& s = out.at(id);
    auto const file = s.file;
    auto const function = s.info;
    auto const& info = out.functions[function];
    auto const where = ast_of(file).at(s.declaration).node.as<ast::fun_decl>().name;
    auto const parameters = out.at(info.parameters);
    auto const& result = out.at(info.result);
    auto is_valid = true;
    auto const invalid = [&](cc::string_view detail)
    {
        report(diagnostic_kind::invalid_entry_point, file, where, detail);
        is_valid = false;
    };

    if (sgl::is_valid(s.intrinsic))
        invalid("an entry point is no @builtin");
    if (!s.operator_spelling.empty())
        invalid("an entry point is no @operator");

    // CHK-294: a workgroup is a compute stage's, and all its memory together fits the portable budget
    auto workgroup_bytes = 0;
    for (auto const binding : out.at(info.bindings))
    {
        auto const& b = out.bindings[out.at(binding).info];
        if (!b.is_workgroup)
            continue;
        if (info.entry_stage != stage::compute && info.entry_stage != stage::mesh && info.entry_stage != stage::task)
            invalid(cc::format("{} is @workgroup memory, which only a compute, a task and a mesh stage have",
                               out.at(binding).name));
        for (auto const& m : out.at(b.members))
            if (m.type != checked_module::error_type)
                workgroup_bytes += workgroup_size_of(m.type);
    }
    if (workgroup_bytes > k_portable_workgroup_bytes)
        invalid(cc::format("its @workgroup bindings hold {} bytes, and a workgroup has {} on every target",
                           workgroup_bytes, k_portable_workgroup_bytes));

    // CHK-520: a bare @compute reads nothing of the group it runs in, whose size the compile chooses
    if (info.is_auto_workgroup)
    {
        auto const stated = cc::string_view("so it states its size, `@compute(64)`");
        for (auto const binding : out.at(info.bindings))
            if (out.bindings[out.at(binding).info].is_workgroup)
                invalid(cc::format("a bare @compute chooses its own workgroup size, and {} is memory of the workgroup, "
                                   "{}",
                                   out.at(binding).name, stated));
        for (auto const& parameter : parameters)
            if (reads_group(parameter.input))
                invalid(cc::format("a bare @compute chooses its own workgroup size, and @{} reads where an invocation "
                                   "stands in it, {}",
                                   info_of(parameter.input).name, stated));
    }

    // CHK-291: what crosses a stage edge holds no array until a target gives it a location per element
    // CHK-397 first: a value of function bodies alone is what the detail names, rather than an array holding it
    // A ray-tracing stage's hit, candidate or box is a prelude struct the flat tree builds from the stage's builtins,
    // so it crosses no edge and may hold what a body holds, an affine3 among it (CHK-408); a payload does cross.
    auto const ray_stages = stage_bit(stage::closest_hit) | stage_bit(stage::any_hit) | stage_bit(stage::intersection);
    // CHK-422: every parameter and result of a shading stage carries matrices and arrays, but a pixel output; ray data never
    auto const is_shading_stage = info.entry_stage == stage::vertex || info.entry_stage == stage::pixel
                               || info.entry_stage == stage::geometry || info.entry_stage == stage::tessellation_control
                               || info.entry_stage == stage::tessellation_evaluation || info.entry_stage == stage::mesh;
    auto const links_parameter = is_shading_stage;
    auto const links_result = is_shading_stage && info.entry_stage != stage::pixel;
    auto const is_built_in_place = [&](type_id type)
    {
        return (stage_bit(info.entry_stage) & ray_stages) != 0 && type != type_id::none
            && type != checked_module::error_type && out.at(type).kind == type_kind::structure
            && is_prelude_file(out.at(out.at(type).symbol).file);
    };
    for (auto const& parameter : parameters)
        if (parameter.input == stage_input::none && is_built_in_place(parameter.type))
        {
            // its own builtin fields are built in place, and what the program hands it, the attributes, crosses
            auto is_reported = false;
            for (auto const& m : out.at(out.at(parameter.type).members))
            {
                if (is_reported || out.builtin_type_of(m.type) != nullptr)
                    continue;
                if (auto const found = local_only_path(m.type); !found.path.empty())
                {
                    unsupported(file, where,
                                cc::format("a {} crossing a stage edge, in {}.{}{}, which no stage edge carries yet, "
                                           "since {}",
                                           out.name_of(found.type), out.name_of(parameter.type), m.name, found.path,
                                           found.reason));
                    is_reported = true;
                }
            }
            if (!is_reported)
                judge_edge_arrays(file, where, parameter.type);
            judge_edge_16_bit(file, where, parameter.type, links_parameter && info.entry_stage != stage::vertex);
        }
        else if (parameter.input == stage_input::none)
        {
            if (!judge_edge_local_only(file, where, parameter.type, links_parameter))
                judge_edge_arrays(file, where, parameter.type, links_parameter);
            judge_edge_16_bit(file, where, parameter.type, links_parameter && info.entry_stage != stage::vertex);
        }
    if (!judge_edge_local_only(file, where, info.result, links_result))
        judge_edge_arrays(file, where, info.result, links_result);
    judge_edge_16_bit(file, where, info.result, links_result);

    // CHK-301 to CHK-306: the geometry and the tessellation stages take arrays of vertices, and are judged apart
    if (info.entry_stage == stage::geometry || info.entry_stage == stage::tessellation_control
        || info.entry_stage == stage::tessellation_evaluation || info.entry_stage == stage::mesh)
    {
        // CHK-571, CHK-573: what reaches the rasterizer may clip, the vertices an evaluation stage returns, a geometry
        // stage appends or a mesh stage writes; what such a stage takes from the stage before, a control stage's
        // factors, a mesh stage's payload and what it writes per triangle hold none
        auto const struct_of = [&](type_id type)
        {
            for (auto depth = 0; depth < 4 && check::is_valid(type) && type != checked_module::error_type; ++depth)
            {
                auto const& t = out.at(type);
                if (t.kind == type_kind::structure)
                    return out.builtin_type_of(type) == nullptr ? type : type_id::none;
                if (t.kind != type_kind::array)
                    return type_id::none;
                type = t.element;
            }
            return type_id::none;
        };
        auto const refuse_clip = [&](type_id type, cc::string_view why)
        {
            if (auto const held = struct_of(type); check::is_valid(held))
                for (auto const& m : out.at(out.at(held).members))
                    if (m.is_clip_distances)
                        invalid(cc::format("'{}' {}, so @clip_distances means nothing on it", m.name, why));
        };
        auto const name = stage_name(info.entry_stage);
        for (auto const& parameter : out.at(info.parameters))
        {
            auto const& t = out.at(parameter.type);
            if (parameter.input != stage_input::none)
                continue;
            if (t.kind == type_kind::stream && info.entry_stage == stage::geometry)
                judge_clip_distances(t.element, "what a geometry stage appends is", false, invalid);
            else if (t.kind == type_kind::stream && info.entry_stage == stage::mesh)
            {
                judge_clip_distances(t.element, "what a mesh stage writes is", false, invalid);
                if (check::is_valid(t.primitive))
                    refuse_clip(t.primitive, "is written per triangle, and clip distances are a vertex's");
            }
            else if (info.entry_stage == stage::mesh)
                refuse_clip(parameter.type, "is a task stage's payload, which reaches no rasterizer");
            else
                refuse_clip(parameter.type, cc::format("reaches the {} stage from the stage before it, and only the "
                                                       "last stage before the rasterizer writes clip distances",
                                                       name));
        }
        if (info.entry_stage == stage::tessellation_evaluation)
            judge_clip_distances(info.result, "a @tessellation_evaluation fun returns", false, invalid);
        else
            refuse_clip(info.result, "reaches no rasterizer");
        auto forward = invalid;
        judge_primitive_stage(id, forward);
        notes[s.info].is_valid_entry = is_valid;
        return;
    }

    // CHK-326: a ray-tracing stage takes what its kind is handed, and its payload as the caller's place
    if (info.entry_stage >= stage::raygen)
    {
        auto forward = invalid;
        judge_ray_stage(id, forward);
        notes[s.info].is_valid_entry = is_valid;
        return;
    }

    // CHK-271: at most one stage struct, first, and then the stage inputs, each of this stage, each once, of its type
    auto structs = 0;
    auto seen = cc::vector<stage_input>();
    for (auto const& parameter : parameters)
    {
        if (parameter.input == stage_input::none)
        {
            // CHK-489: a pixel stage may take a second struct right after its first, what a mesh stage wrote per triangle
            auto const is_per_triangle = info.entry_stage == stage::pixel && structs == 1 && seen.empty();
            if ((!seen.empty() || structs > 0) && !is_per_triangle)
                invalid("an entry point takes its stage struct first, and stage inputs after it");
            ++structs;
            continue;
        }
        auto const& input = info_of(parameter.input);
        if (input.in_stage != info.entry_stage && (input.also_in & stage_bit(info.entry_stage)) == 0)
        {
            auto stages = cc::vector<stage>();
            stages.push_back(input.in_stage);
            for (auto k = u8(stage::vertex); k <= u8(stage::callable); ++k)
                if (stage(k) != input.in_stage && (input.also_in & stage_bit(stage(k))) != 0)
                    stages.push_back(stage(k));
            auto listed = cc::string(stage_name(stages[0]));
            for (auto i = isize(1); i < stages.size(); ++i)
                listed.appendf("{}{}", i + 1 == stages.size() ? " and " : ", ", stage_name(stages[i]));
            invalid(cc::format("@{} is an input of the {} stage{}", input.name, listed, stages.size() > 1 ? "s" : ""));
        }
        else if (out.name_of(parameter.type) != input.type)
            invalid(cc::format("a @{} parameter is an {}", input.name, input.type));
        for (auto const other : seen)
            if (other == parameter.input)
                invalid(cc::format("@{} is taken twice", input.name));
        seen.push_back(parameter.input);
    }
    auto const* const stage_struct = structs >= 1 && parameters[0].input == stage_input::none ? &parameters[0] : nullptr;

    if (info.entry_stage == stage::compute)
    {
        // A compute entry point is dispatched over a grid and hands nothing back, and is given nothing but its inputs.
        if (info.result != checked_module::void_type)
            invalid("a @compute fun returns nothing");
        if (stage_struct != nullptr)
            invalid("a @compute fun takes stage inputs alone, such as `@thread_id id: int3`");
        notes[s.info].is_valid_entry = is_valid;
        return;
    }

    // A vertex stage may draw from no vertex buffer at all; a pixel stage always takes what the vertex stage hands on.
    if (info.entry_stage == stage::pixel && stage_struct == nullptr)
        invalid("a @pixel fun takes the struct its vertex stage returns");
    else if (stage_struct != nullptr && info.entry_stage == stage::vertex
             && out.at(stage_struct->type).edge != stage::vertex)
        invalid("the struct parameter of a @vertex fun is a @vertex struct");
    else if (stage_struct != nullptr && out.at(stage_struct->type).is_opaque)
        invalid("the struct parameter of an entry point is a struct with fields");

    // CHK-273: what crosses from the vertex to the pixel stage says how; an integer can only cross flat, and nothing
    // that does not cross is interpolated at all
    auto const judge_link = [&](type_id link)
    {
        for (auto const& m : out.at(out.at(link).members))
        {
            // an array crosses as its elements, which are what crosses flat or interpolated (CHK-422)
            auto const crossing = m.type != checked_module::error_type && out.builtin_type_of(m.type) == nullptr
                                       && out.at(m.type).kind == type_kind::array
                                    ? out.at(m.type).element
                                    : m.type;
            auto const* const record = out.builtin_type_of(crossing);
            auto const is_integer = record != nullptr
                                 && (record->leaf_kind == value_kind::scalar_int
                                     || record->leaf_kind == value_kind::scalar_uint || is_64_bit(record->leaf_kind));
            // CHK-419: the layer is the rasterizer's, and the pixel stage reads the one its primitive went to
            if (m.is_layer && m.has_interpolate)
                invalid(cc::format("the @layer member '{}' is the rasterizer's, and is no interpolated value", m.name));
            // CHK-534: so is the viewport, which the pixel stage reads as the one its primitive went to
            if (m.is_viewport_index && m.has_interpolate)
                invalid(cc::format("the @viewport_index member '{}' is the rasterizer's, and is no interpolated value",
                                   m.name));
            if (is_integer && !m.is_layer && !m.is_viewport_index && m.interpolate.kind != interpolation::kind_t::flat)
                invalid(cc::format("the {} member '{}' crosses stages only flat: write `@interpolate(.flat)`",
                                   out.name_of(m.type), m.name));
            if (m.has_interpolate && m.is_position)
                invalid(cc::format("the @position member '{}' is the rasterizer's, and is no interpolated value", m.name));
            // CHK-581: only the position is computed alike in every pipeline, which is what a depth prepass relies on
            if (m.is_invariant && !m.is_position)
                invalid(cc::format("@invariant stands beside @position alone, and '{}' is no @position member", m.name));
            // CHK-571: the clip distances are the rasterizer's too, which judge_clip_distances says of the stage
            // that writes them; the pixel stage takes the same struct
            if (m.is_clip_distances && (m.has_interpolate || m.is_per_draw) && info.entry_stage == stage::pixel)
                invalid(cc::format("the @clip_distances member '{}' is the rasterizer's, and takes no @interpolate "
                                   "and no @per_draw",
                                   m.name));
            // CHK-393: what is the same across a draw crosses flat, which @per_draw says already
            if (m.is_per_draw && m.is_position)
                invalid(cc::format("the @position member '{}' differs between the vertices of a draw, so it is no "
                                   "@per_draw value",
                                   m.name));
            else if (m.is_per_draw && m.interpolate.kind != interpolation::kind_t::flat)
                invalid(cc::format("a @per_draw member crosses flat, so '{}' takes no other @interpolate", m.name));
        }
    };
    auto const judge_uninterpolated = [&](type_id edge)
    {
        for (auto const& m : out.at(out.at(edge).members))
        {
            if (m.has_interpolate)
                invalid(cc::format("'{}' crosses no stage edge, so @interpolate means nothing on it", m.name));
            if (m.is_layer)
                invalid(cc::format("'{}' reaches no rasterizer, so @layer means nothing on it", m.name));
            if (m.is_viewport_index)
                invalid(cc::format("'{}' reaches no rasterizer, so @viewport_index means nothing on it", m.name));
            if (m.is_clip_distances)
                invalid(cc::format("'{}' reaches no rasterizer, so @clip_distances means nothing on it", m.name));
            if (m.is_per_draw)
                invalid(cc::format("'{}' crosses no stage edge, so @per_draw means nothing on it", m.name));
        }
    };
    if (info.entry_stage == stage::vertex && stage_struct != nullptr)
        judge_uninterpolated(stage_struct->type);

    if (info.entry_stage == stage::pixel)
    {
        // CHK-418: one color value is the one target of a @pixel struct the checker mints, and nothing is no target
        if (result.edge != stage::pixel && info.result != checked_module::void_type)
        {
            if (is_color_value(info.result))
                out.functions.own(function).pixel_targets = pixel_targets_of(id, info.result);
            else
                invalid("a @pixel fun returns a @pixel struct, one color value or nothing");
        }
        else if (result.edge != stage::pixel)
        {
        }
        else
        {
            judge_uninterpolated(info.result);
            // CHK-276: one depth and one sample mask at most, since each is the pixel's one value
            auto depths = 0;
            auto masks = 0;
            for (auto const& m : out.at(result.members))
            {
                depths += m.output != pixel_output::color && m.output != pixel_output::sample_mask ? 1 : 0;
                masks += m.output == pixel_output::sample_mask ? 1 : 0;
            }
            if (depths > 1 || masks > 1)
                invalid("a @pixel struct has at most one @depth member and one @sample_mask member");
        }
        if (stage_struct != nullptr)
            judge_link(stage_struct->type);
    }
    else
    {
        auto positions = 0;
        auto is_hpos4 = true;
        for (auto const& m : out.at(result.members))
            if (m.is_position)
            {
                ++positions;
                auto const& type = out.at(m.type);
                auto const* const record = out.builtin_type_of(m.type);
                is_hpos4 = is_hpos4 && type.kind == type_kind::structure && record != nullptr
                        && record->name == builtins::k_hpos4;
            }
        // CHK-419: one layer at most, a uint, as every target's layer output is
        auto layers = 0;
        for (auto const& m : out.at(result.members))
            if (m.is_layer)
            {
                ++layers;
                if (m.type != checked_module::error_type && out.name_of(m.type) != builtins::k_uint)
                    invalid(cc::format("the @layer field '{}' of a @vertex fun is a uint", m.name));
            }
        if (layers > 1)
            invalid("a @vertex fun returns a struct with at most one @layer field");
        // CHK-534: one viewport at most, a uint, as every target's viewport output is
        auto viewports = 0;
        for (auto const& m : out.at(result.members))
            if (m.is_viewport_index)
            {
                ++viewports;
                if (m.type != checked_module::error_type && out.name_of(m.type) != builtins::k_uint)
                    invalid(cc::format("the @viewport_index field '{}' of a @vertex fun is a uint", m.name));
            }
        if (viewports > 1)
            invalid("a @vertex fun returns a struct with at most one @viewport_index field");
        judge_clip_distances(info.result, "a @vertex fun returns", true, invalid);
        // CHK-90: a vertex stage before a tessellation stage hands on control points, which have none
        if (positions > 1)
            invalid("a @vertex fun returns a struct with at most one @position field");
        else if (!is_hpos4)
            invalid("the @position field of a @vertex fun is an hpos4");
        judge_link(info.result);
    }

    notes[function].is_valid_entry = is_valid;
}

cc::span<stage_input_info const> sgl::check::stage_inputs()
{
    static constexpr stage_input_info k_inputs[] = {
        {.input = stage_input::vertex_index, .name = "vertex_index", .in_stage = stage::vertex, .type = "int"},
        {.input = stage_input::instance_index, .name = "instance_index", .in_stage = stage::vertex, .type = "int"},
        // CHK-272: WGSL has no builtin for it, so it is a feature WebGPU lacks
        {.input = stage_input::first_instance,
         .name = "first_instance",
         .in_stage = stage::vertex,
         .type = "int",
         .feature = i32(feature::first_instance)},
        {.input = stage_input::is_front_facing, .name = "is_front_facing", .in_stage = stage::pixel, .type = "bool"},
        {.input = stage_input::sample_index,
         .name = "sample_index",
         .in_stage = stage::pixel,
         .type = "int",
         .feature = i32(feature::sample_rate_shading)},
        {.input = stage_input::sample_mask, .name = "sample_mask", .in_stage = stage::pixel, .type = "uint"},
        {.input = stage_input::primitive_id,
         .name = "primitive_id",
         .in_stage = stage::pixel,
         .also_in = u16(stage_bit(stage::geometry) | stage_bit(stage::tessellation_control)
                        | stage_bit(stage::tessellation_evaluation)),
         .type = "int",
         .feature = i32(feature::primitive_index)},
        {.input = stage_input::thread_id,
         .name = "thread_id",
         .in_stage = stage::compute,
         .also_in = u16(stage_bit(stage::mesh) | stage_bit(stage::task)),
         .type = "int3"},
        {.input = stage_input::local_thread_id,
         .name = "local_thread_id",
         .in_stage = stage::compute,
         .also_in = u16(stage_bit(stage::mesh) | stage_bit(stage::task)),
         .type = "int3"},
        {.input = stage_input::local_thread_index,
         .name = "local_thread_index",
         .in_stage = stage::compute,
         .also_in = u16(stage_bit(stage::mesh) | stage_bit(stage::task)),
         .type = "int"},
        {.input = stage_input::workgroup_id,
         .name = "workgroup_id",
         .in_stage = stage::compute,
         .also_in = u16(stage_bit(stage::mesh) | stage_bit(stage::task)),
         .type = "int3"},
        // its type is the domain's, which the factors struct says: CHK-306 judges it
        {.input = stage_input::domain_location,
         .name = "domain_location",
         .in_stage = stage::tessellation_evaluation,
         .type = "float3"},
        // CHK-327: every ray-tracing stage knows which ray of the launch it runs for
        {.input = stage_input::launch_id,
         .name = "launch_id",
         .in_stage = stage::raygen,
         .also_in = u16(stage_bit(stage::miss) | stage_bit(stage::closest_hit) | stage_bit(stage::any_hit)
                        | stage_bit(stage::intersection) | stage_bit(stage::callable)),
         .type = "int3"},
        {.input = stage_input::launch_size,
         .name = "launch_size",
         .in_stage = stage::raygen,
         .also_in = u16(stage_bit(stage::miss) | stage_bit(stage::closest_hit) | stage_bit(stage::any_hit)
                        | stage_bit(stage::intersection) | stage_bit(stage::callable)),
         .type = "int3"},
        // CHK-272: a subgroup is a feature in every stage that has one
        {.input = stage_input::subgroup_size,
         .name = "subgroup_size",
         .in_stage = stage::pixel,
         .also_in = u16(stage_bit(stage::compute)),
         .type = "int",
         .feature = i32(feature::subgroups),
         .needs_feature_everywhere = true},
        {.input = stage_input::subgroup_invocation_id,
         .name = "subgroup_invocation_id",
         .in_stage = stage::pixel,
         .also_in = u16(stage_bit(stage::compute)),
         .type = "int",
         .feature = i32(feature::subgroups),
         .needs_feature_everywhere = true},
        // CHK-437: one draw of several views, which WebGPU has on no device
        {.input = stage_input::view_index,
         .name = "view_index",
         .in_stage = stage::vertex,
         .also_in = u16(stage_bit(stage::pixel)),
         .type = "int",
         .feature = i32(feature::view_instancing),
         .needs_feature_everywhere = true},
    };
    return k_inputs;
}

stage_input_info const& sgl::check::info_of(stage_input input)
{
    for (auto const& i : stage_inputs())
        if (i.input == input)
            return i;
    CC_UNREACHABLE("a stage input without an entry in stage_inputs()");
}

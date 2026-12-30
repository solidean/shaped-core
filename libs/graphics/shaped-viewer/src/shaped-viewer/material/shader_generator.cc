#include "shader_generator.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/log.hh>
#include <clean-core/container/byte_stream_builder.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/format.hh>
#include <shaped-viewer/material/impl/material_hash.hh>
#include <shaped-viewer/material/material_type.hh>
#include <shaped-viewer/scene/mesh_attribute.hh>
#include <shaped-viewer/scene/resident_mesh.hh>

namespace sv
{
namespace
{
constexpr i32 slot_alignment = 4;         ///< raw buffer loads are 4-byte granular, so every slot starts on 4
constexpr i32 attribute_desc_size = 12;   ///< sv::attribute_desc: buffer, offset, stride
constexpr i32 sample_transform_size = 32; ///< two float4s: the scale, then the bias

[[nodiscard]] i32 align_up(i32 value, i32 alignment)
{
    return (value + alignment - 1) / alignment * alignment;
}

/// The `material.interpolate_*` / `material.load_element_*` suffix for a component count.
[[nodiscard]] cc::string_view load_suffix(int components)
{
    switch (components)
    {
    case 1:
        return "f1";
    case 2:
        return "f2";
    case 3:
        return "f3";
    case 4:
        return "f4";
    default:
        return "";
    }
}

/// The `xyzw` prefix that narrows a `float4` to `components` — what a scale or a bias is read through.
[[nodiscard]] cc::string_view component_swizzle(int components)
{
    switch (components)
    {
    case 1:
        return "x";
    case 2:
        return "xy";
    case 3:
        return "xyz";
    default:
        return "xyzw";
    }
}

/// How a frequency is read: one element, or three blended across a triangle.
enum class load_shape
{
    flat,        ///< one element, indexed directly
    barycentric, ///< three corners weighted by `ctx.barycentrics`
};

[[nodiscard]] load_shape shape_of(attribute_frequency f)
{
    switch (f)
    {
    case attribute_frequency::per_vertex:
    case attribute_frequency::per_corner:
        return load_shape::barycentric;
    default:
        // `per_triangle` is one element for the whole primitive, whichever geometry numbered it.
        return load_shape::flat;
    }
}

/// The parameter block: one slot per thing the shader has to be told at run time, in signature order.
[[nodiscard]] material_parameter_layout build_layout(resolved_material const& r)
{
    auto layout = material_parameter_layout();
    auto offset = 0;

    auto const push = [&](cc::string name, material_slot_kind kind, i32 size, attribute_format format, i32 index)
    {
        offset = align_up(offset, slot_alignment);
        layout.slots.push_back({.name = cc::move(name),
                                .kind = kind,
                                .offset = offset,
                                .size_bytes = size,
                                .format = format,
                                .attribute_index = index});
        offset += size;
    };

    for (auto i = 0; i < r.attributes.size(); ++i)
    {
        auto const& a = r.attributes[i];
        switch (a.frequency)
        {
        case material_frequency::material_type:
        case material_frequency::material:
        case material_frequency::mesh_instance:
            push(cc::string(a.name), material_slot_kind::constant, a.format.size_bytes(), a.format, i32(i));
            break;

        case material_frequency::mesh_attribute:
            push(cc::string(a.name), material_slot_kind::attribute_descriptor, attribute_desc_size, a.format, i32(i));
            break;

        case material_frequency::material_texture:
        case material_frequency::mesh_texture_binding:
            push(cc::string(a.name), material_slot_kind::texture_index, i32(sizeof(u32)), a.format, i32(i));
            push(cc::format("{}.uv", a.name), material_slot_kind::attribute_descriptor, attribute_desc_size,
                 attribute_format::of_vector(scalar_type::f32, 2), i32(i));

            // Only when there is something to apply: an identity transform is the overwhelming majority, and it must
            // cost neither a slot nor an instruction.
            if (!a.sample->transform.is_identity(a.format.component_count()))
                push(cc::format("{}.transform", a.name), material_slot_kind::sample_transform, sample_transform_size,
                     attribute_format::of_vector(scalar_type::f32, 4), i32(i));
            break;
        }
    }

    layout.size_bytes = align_up(offset, slot_alignment);
    return layout;
}

/// The slot serving `index` of the given kind, which `build_layout` guarantees exists.
[[nodiscard]] material_slot const& slot_for(material_parameter_layout const& layout, i32 index, material_slot_kind kind)
{
    for (auto const& s : layout.slots)
        if (s.attribute_index == index && s.kind == kind)
            return s;
    CC_UNREACHABLE("the layout has a slot for every attribute it was built from");
}

/// Which of the layout's texture slots attribute `index`'s is, counted in slot order: its texture and sampler in `sv_textures`.
[[nodiscard]] i32 texture_ordinal(material_parameter_layout const& layout, i32 index)
{
    auto ordinal = 0;
    for (auto const& s : layout.slots)
    {
        if (s.kind != material_slot_kind::texture_index)
            continue;
        if (s.attribute_index == index)
            return ordinal;
        ++ordinal;
    }
    CC_UNREACHABLE("the layout has a texture slot for every sampled attribute");
}

/// How many texture slots the layout holds, which is how many textures `sv_textures` binds.
[[nodiscard]] i32 texture_count(material_parameter_layout const& layout)
{
    auto count = 0;
    for (auto const& s : layout.slots)
        if (s.kind == material_slot_kind::texture_index)
            ++count;
    return count;
}

/// The `xyzw` letter one selector names, or empty for a constant one: SGL's swizzle letters are the field names.
[[nodiscard]] cc::string_view channel_letter(texture_channel c)
{
    switch (c)
    {
    case texture_channel::r:
        return "x";
    case texture_channel::g:
        return "y";
    case texture_channel::b:
        return "z";
    case texture_channel::a:
        return "w";
    case texture_channel::zero:
    case texture_channel::one:
        return {};
    }
    return {};
}

/// The float vector type of `components` lanes.
[[nodiscard]] cc::string_view float_type(int components)
{
    switch (components)
    {
    case 1:
        return "float";
    case 2:
        return "float2";
    case 3:
        return "float3";
    default:
        return "float4";
    }
}

/// `value`, a float expression of `format`'s lane count, converted to `format` where that is an integer type.
[[nodiscard]] cc::string as_format(cc::string value, attribute_format format)
{
    if (format.scalar == scalar_type::f32)
        return value;
    return cc::format("({}) as {}", value, sgl_type_of(format));
}

/// The float expression filling an attribute of `format` from the `float4` named `texel`.
///
/// A swizzle whose every read selector names a channel stays a letter swizzle — `texel.xyz`, or `texel` itself when all four
/// are taken straight through — which is what a texture written for its own attribute generates.
/// A `zero` or `one` selector cannot be spelled that way, so those widen through a constructor instead.
/// Either form narrows or widens to `component_count()`, so a 4-channel texture serving a scalar attribute reads one channel.
[[nodiscard]] cc::string texel_expression(channel_swizzle const& z, attribute_format format)
{
    auto const components = format.component_count();

    auto letters = cc::string();
    for (auto i = 0; i < components; ++i)
    {
        auto const letter = channel_letter(z.components[i]);
        if (letter.empty())
        {
            letters.clear();
            break;
        }
        letters += letter;
    }

    if (!letters.empty())
        return components == 4 && z.is_identity(4) ? cc::string("texel") : cc::format("texel.{}", letters);

    auto const component = [&](texture_channel c) -> cc::string
    {
        if (c == texture_channel::zero)
            return "0.0";
        if (c == texture_channel::one)
            return "1.0";
        return cc::format("texel.{}", channel_letter(c));
    };
    if (components == 1)
        return component(z.components[0]);

    auto args = cc::string();
    for (auto i = 0; i < components; ++i)
    {
        if (i > 0)
            args += ", ";
        args += component(z.components[i]);
    }
    return cc::format("{}({})", float_type(components), args);
}

/// The element index (or indices) a frequency reads.
///
/// `per_triangle` is `ctx.primitive` whichever geometry numbered it, which is what makes one generated body serve a mesh and a
/// quadric batch alike.
[[nodiscard]] cc::string_view element_expression(attribute_frequency f)
{
    switch (f)
    {
    case attribute_frequency::per_vertex:
        return "ctx.corner";
    case attribute_frequency::per_corner:
        return "material.corner_elements(ctx)";
    case attribute_frequency::per_triangle:
        return "ctx.primitive";
    default:
        CC_UNREACHABLE("a mesh attribute a material reads is per_vertex, per_corner or per_triangle");
    }
}

/// What differs between the stages a material's body is spelled for: how a texture picks its level, whether an index
/// is marked, and whether its buffers are bindless slots or the bound mode's pools.
///
/// Everything else — the loads, the fragment, the layout — is the same text for a traced hit and a rasterized pixel.
struct body_spelling
{
    /// Whether every sample names level 0, which a hit has to since it has no derivatives, or lets the pixel's derivatives pick it.
    /// A pixel's cutout does not read through these loads: `raster.is_cut` reads `tracer.instance_opacity`, at level 0 as a hit does.
    bool explicit_level = true;
    /// What an index into a bindless table is written behind: `nonuniform ` at a hit, where the lanes of a wave hit
    /// different instances, and nothing in a pixel, whose instance is `@per_draw` (`raster.varyings`).
    cc::string_view mark = "nonuniform ";
    /// Whether the body reads the bound raster mode's pools, `raster_bound.bound`, in place of `tracer.bindless`.
    /// A record's offsets are the same either way; its slots are simply not read.
    bool bound = false;
    /// With `bound`: whether the material samples textures, which its own group `sv_textures` holds beside the pools.
    bool textured = false;

    /// The groups the body's functions list.
    [[nodiscard]] cc::string_view group() const
    {
        if (!bound)
            return "tracer.bindless";
        return textured ? "raster_bound.bound, sv_textures" : "raster_bound.bound";
    }

    /// The buffer holding the parameter block whose slot is the local `block`.
    [[nodiscard]] cc::string params() const
    {
        return bound ? cc::string("raster_bound.bound.params") : cc::format("tracer.bindless.buffers[{}block]", mark);
    }

    /// The buffer holding the attribute the descriptor named `desc` names, whose slot is the local `<desc>_buffer`.
    [[nodiscard]] cc::string attributes(cc::string_view desc) const
    {
        return bound ? cc::string("raster_bound.bound.attributes")
                     : cc::format("tracer.bindless.buffers[{}{}_buffer]", mark, desc);
    }
};

/// The spelling a hit group and a wavefront shade kernel read their attributes in.
constexpr auto traced_spelling = body_spelling{};

/// The spelling a raster pixel stage reads its attributes in.
constexpr auto raster_spelling = body_spelling{.explicit_level = false, .mark = ""};

/// The spelling the bound raster mode's pixel stage reads its attributes in: the pools of `raster_bound.bound`.
constexpr auto bound_spelling = body_spelling{.explicit_level = false, .mark = "", .bound = true};

/// The load of mesh attribute `binding` through the descriptor named `desc`, as a float expression of `components` lanes.
/// It reads a bindless buffer through a local `<desc>_buffer`, since only a name may stand as a non-uniform index.
[[nodiscard]] cc::string mesh_load(mesh_attribute_binding const& binding,
                                   cc::string_view desc,
                                   int components,
                                   bool rotates,
                                   body_spelling const& spelling)
{
    auto const buffer = spelling.attributes(desc);
    if (shape_of(binding.frequency) == load_shape::flat)
        return cc::format("material.load_element_{}({}, {}, {})", load_suffix(components), buffer, desc,
                          element_expression(binding.frequency));
    // A rotation blends as one: the three corners are aligned into a common hemisphere before they are summed.
    auto const blend = rotates ? cc::string("rotation") : cc::string(load_suffix(components));
    return cc::format("material.interpolate_{}({}, {}, {}, ctx.barycentrics)", blend, buffer, desc,
                      element_expression(binding.frequency));
}

/// `fun sv_attribute_<name>(ctx)`: the load of attribute `index`, out of the parameter block, a mesh attribute or a texture.
/// With `at_uv`, a texture's `fun sv_<name>_at(ctx, at)` instead, read at the uv `at` rather than the hit's own.
[[nodiscard]] cc::string attribute_function(resolved_material const& r,
                                            material_parameter_layout const& layout,
                                            i32 index,
                                            body_spelling const& spelling,
                                            bool at_uv = false)
{
    auto const& a = r.attributes[index];
    auto const components = a.format.component_count();
    auto const params = spelling.params();

    auto out = cc::string();
    if (at_uv)
        cc::format_append(out, "fun sv_{}_at(ctx: material.shading_context, at: float2){{{}}} -> {}:\n", a.name,
                          spelling.group(), sgl_type_of(a.format));
    else
        cc::format_append(out, "fun sv_attribute_{}(ctx: material.shading_context){{{}}} -> {}:\n", a.name,
                          spelling.group(), sgl_type_of(a.format));
    if (!spelling.bound)
        out += "    let block = ctx.param_buffer as int\n";

    switch (a.frequency)
    {
    case material_frequency::material_type:
    case material_frequency::material:
    case material_frequency::mesh_instance:
    {
        // A constant is read out of the parameter block whatever it is worth, which is why gold and copper share this source.
        auto const& s = slot_for(layout, index, material_slot_kind::constant);
        auto const load = components == 1 ? cc::string("load") : cc::format("load{}", components);
        auto const raw = cc::format("{}.{}(ctx.param_offset + {}u)", params, load, s.offset);
        auto value = raw;
        if (a.format.scalar == scalar_type::f32)
            value = cc::format("reinterpret_as_float({})", raw);
        else if (a.format.scalar == scalar_type::i32)
            value = cc::format("reinterpret_as_int({})", raw);
        cc::format_append(out, "    return {}\n", value);
        break;
    }

    case material_frequency::mesh_attribute:
    {
        auto const& s = slot_for(layout, index, material_slot_kind::attribute_descriptor);
        cc::format_append(out, "    let desc = material.load_attribute_desc({}, ctx.param_offset + {}u)\n", params,
                          s.offset);
        if (!spelling.bound)
            out += "    let desc_buffer = desc.buffer as int\n";
        auto const rotates = a.interpolation == attribute_interpolation::rotation;
        cc::format_append(out, "    return {}\n",
                          as_format(mesh_load(*a.attribute, "desc", components, rotates, spelling), a.format));
        break;
    }

    case material_frequency::material_texture:
    case material_frequency::mesh_texture_binding:
    {
        auto const& uv_slot = slot_for(layout, index, material_slot_kind::attribute_descriptor);
        cc::format_append(out, "    let uv_desc = material.load_attribute_desc({}, ctx.param_offset + {}u)\n", params,
                          uv_slot.offset);
        if (!spelling.bound)
            out += "    let uv_desc_buffer = uv_desc.buffer as int\n";
        // A uv is only ever a triangle attribute, so the two shapes are the barycentric one and the flat one.
        // Every texture reads where a relief's parallax found the ray meets it, the hit's own uv elsewhere.
        if (at_uv)
            out += "    let uv = at\n";
        else
            cc::format_append(out, "    let uv = {} + ctx.uv_offset\n", mesh_load(*a.uv, "uv_desc", 2, false, spelling));
        if (spelling.bound)
        {
            // The material's own group holds the texture and its sampler, so the block's texture slot is not read.
            auto const k = texture_ordinal(layout, index);
            cc::format_append(out, "    let texel = sv_textures.t{0}.sample(uv, sv_textures.s{0})\n", k);
        }
        else
        {
            auto const& tex = slot_for(layout, index, material_slot_kind::texture_index);
            cc::format_append(out, "    let image = {}.load(ctx.param_offset + {}u) as int\n", params, tex.offset);
            // At a hit, which has no derivatives, the gradients are the ray cone's: its footprint's two axes through this uv's edges.
            // A flat uv has one value per triangle and so no footprint, which samples the base level.
            // Emission and opacity sample the base level wherever they are read: next-event estimation and an any-hit read
            // them with no cone, and a light or a cutout that a bounce ray sees blurred would weigh against one it does not.
            // The texel is named because a constant selector reads it twice.
            auto const base_level_only
                = r.type != nullptr
               && (a.name == r.type->emission_color_attribute || a.name == r.type->emission_scale_attribute
                   || a.name == r.type->opacity_attribute);
            auto level = cc::string();
            if (spelling.explicit_level && base_level_only)
                level = ", level = 0.0";
            else if (spelling.explicit_level)
            {
                auto const edges
                    = shape_of(a.uv->frequency) == load_shape::flat
                        ? cc::string("float4(0.0, 0.0, 0.0, 0.0)")
                        : cc::format("material.uv_edges(tracer.bindless.buffers[{}uv_desc_buffer], uv_desc, {})",
                                     spelling.mark, element_expression(a.uv->frequency));
                cc::format_append(out, "    let grads = material.texture_gradients(ctx, {})\n", edges);
                level = ", grad_x = grads.xy, grad_y = grads.zw";
            }
            cc::format_append(out,
                              "    let texel = tracer.bindless.textures_2d[{}image].sample(uv, tracer.bindless.{}{})\n",
                              spelling.mark, sgl_palette_sampler(a.sample->sampler), level);
        }

        auto value = texel_expression(a.sample->swizzle, a.format);

        // The scale and the bias are parameters rather than literals, so a material changing only its normal scale re-uses this source.
        if (!a.sample->transform.is_identity(components))
        {
            auto const& tf = slot_for(layout, index, material_slot_kind::sample_transform);
            auto const lanes = component_swizzle(components);
            cc::format_append(out,
                              "    let scale = reinterpret_as_float({0}.load4(ctx.param_offset + {1}u))\n"
                              "    let bias = reinterpret_as_float({0}.load4(ctx.param_offset + {2}u))\n",
                              params, tf.offset, tf.offset + 16);
            value = cc::format("{} * scale.{} + bias.{}", value, lanes, lanes);
        }
        cc::format_append(out, "    return {}\n", as_format(cc::move(value), a.format));
        break;
    }
    }
    return out;
}

/// `fun sv_parallax(ctx, g)`: `ctx` with the uv offset where the hit's ray meets the type's relief, or `ctx` itself.
/// A relief marches only where the type declares a height and it is bound to a texture, read through a uv per corner.
/// The march steps the ray down from the face, which stands at the top, to the bottom, and refines the crossing linearly
/// (Tatarchuk, "Practical Parallax Occlusion Mapping", 2006); the height is read at the hit's ray-cone level.
[[nodiscard]] cc::string parallax_function(resolved_material const& r,
                                           material_parameter_layout const& layout,
                                           body_spelling const& spelling)
{
    auto out = cc::string("fun sv_parallax(ctx: material.shading_context, g: tracer.hit_geometry){tracer.bindless} -> "
                          "material.shading_context:\n");
    auto height = i32(-1);
    if (r.type != nullptr && !r.type->height_attribute.empty())
        for (auto i = 0; i < r.attributes.size(); ++i)
            if (r.attributes[i].name == r.type->height_attribute)
                height = i32(i);
    auto const textured = height >= 0
                       && (r.attributes[height].frequency == material_frequency::material_texture
                           || r.attributes[height].frequency == material_frequency::mesh_texture_binding)
                       && shape_of(r.attributes[height].uv->frequency) != load_shape::flat;
    if (!textured)
    {
        out += "    return ctx\n";
        return out;
    }

    auto const& a = r.attributes[height];
    auto const& uv_slot = slot_for(layout, height, material_slot_kind::attribute_descriptor);
    cc::format_append(
        out,
        "    let top = sv_attribute_{}(ctx)\n"
        "    let bottom = sv_attribute_{}(ctx)\n"
        "    if top <= bottom => return ctx\n"
        "    let block = ctx.param_buffer as int\n"
        "    let uv_desc = material.load_attribute_desc(tracer.bindless.buffers[{}block], ctx.param_offset + {}u)\n"
        "    let uv_desc_buffer = uv_desc.buffer as int\n"
        "    let corners = {}\n"
        "    let u0 = material.load_element_f2(tracer.bindless.buffers[{}uv_desc_buffer], uv_desc, corners.x)\n"
        "    let u1 = material.load_element_f2(tracer.bindless.buffers[{}uv_desc_buffer], uv_desc, corners.y)\n"
        "    let u2 = material.load_element_f2(tracer.bindless.buffers[{}uv_desc_buffer], uv_desc, corners.z)\n"
        "    let velocity = material.parallax_velocity(u1 - u0, u2 - u0, g.e1, g.e2, g.dir)\n"
        "    if velocity.z == 0.0 => return ctx\n"
        "    let uv = u0 * ctx.barycentrics.x + u1 * ctx.barycentrics.y + u2 * ctx.barycentrics.z\n"
        "    let depth_range = top - bottom\n"
        "    let mut prev_depth = 0.0\n"
        "    let mut prev_gap = top - sv_{}_at(ctx, uv)\n"
        "    if prev_gap <= 0.0 => return ctx\n"
        "    let mut hit = depth_range\n"
        "    for i in 1 ..= 32:\n"
        "        let depth = depth_range * (i as float) / 32.0\n"
        "        let gap = top - sv_{}_at(ctx, uv + velocity.xy * depth) - depth\n"
        "        if gap <= 0.0:\n"
        "            hit = prev_depth + (depth - prev_depth) * prev_gap / (prev_gap - gap)\n"
        "            break\n"
        "        prev_depth = depth\n"
        "        prev_gap = gap\n"
        "    let mut moved = ctx\n"
        "    moved.uv_offset = velocity.xy * hit\n"
        // the ray went on past the face to the relief, by the depth over the cosine, and its cone widened with it
        "    let facing = max(abs(dot(normalize(cross(g.e1, g.e2)), g.dir)), 0.05)\n"
        "    let grow = (g.t + hit / facing) / max(g.t, 1e-9)\n"
        "    moved.footprint_a = ctx.footprint_a * grow\n"
        "    moved.footprint_b = ctx.footprint_b * grow\n"
        "    return moved\n",
        r.type->height_top_attribute, r.type->height_bottom_attribute, spelling.mark, uv_slot.offset,
        element_expression(a.uv->frequency), spelling.mark, spelling.mark, spelling.mark, a.name, a.name);
    return out;
}

/// `fun sv_<name>_at(ctx, at)`: attribute `index` read at a uv the fragment or a relief chose, rather than the mesh's own.
///
/// A texture samples there, through the same swizzle and transform; any other attribute has no uv to move and returns its value.
/// So a fragment written against it compiles whichever frequency the attribute resolved at.
[[nodiscard]] cc::string at_uv_function(resolved_material const& r,
                                        material_parameter_layout const& layout,
                                        i32 index,
                                        body_spelling const& spelling)
{
    auto const& a = r.attributes[index];
    if (a.frequency == material_frequency::material_texture || a.frequency == material_frequency::mesh_texture_binding)
        return attribute_function(r, layout, index, spelling, true);
    return cc::format("fun sv_{0}_at(ctx: material.shading_context, at: float2){{{1}}} -> {2}:\n"
                      "    return sv_attribute_{0}(ctx)\n",
                      a.name, spelling.group(), sgl_type_of(a.format));
}

/// Module `material`'s `frequency_*` for a mesh attribute's frequency.
[[nodiscard]] u32 frequency_code(attribute_frequency f)
{
    switch (f)
    {
    case attribute_frequency::per_vertex:
        return 1;
    case attribute_frequency::per_corner:
        return 2;
    default:
        return 0;
    }
}

/// `tracer.texel_channel`'s number for one swizzle selector.
[[nodiscard]] u32 channel_code(texture_channel c)
{
    switch (c)
    {
    case texture_channel::r:
        return 0;
    case texture_channel::g:
        return 1;
    case texture_channel::b:
        return 2;
    case texture_channel::a:
        return 3;
    case texture_channel::zero:
        return 4;
    case texture_channel::one:
        return 5;
    }
    return 0;
}

/// Where `r`'s cutout opacity lives in `layout`, or `none` where the permutation cannot cut out.
///
/// It cannot where the type declares no opacity attribute, or where nothing supplied it: at `material_type` frequency the
/// value is the signature's own default, and an any-hit would run at every intersection to reject nothing.
[[nodiscard]] material_opacity opacity_of(resolved_material const& r, material_parameter_layout const& layout)
{
    auto out = material_opacity();
    if (r.type->opacity_attribute.empty())
        return out;

    for (auto i = 0; i < r.attributes.size(); ++i)
    {
        auto const& a = r.attributes[i];
        if (a.name != r.type->opacity_attribute)
            continue;

        switch (a.frequency)
        {
        case material_frequency::material_type:
            // The signature's own default, which nothing supplied: it cannot cut out.
            break;

        case material_frequency::material:
        case material_frequency::mesh_instance:
            out.kind = material_value_kind::constant;
            out.offset = u32(slot_for(layout, i32(i), material_slot_kind::constant).offset);
            break;

        case material_frequency::mesh_attribute:
            out.kind = material_value_kind::attribute;
            out.offset = u32(slot_for(layout, i32(i), material_slot_kind::attribute_descriptor).offset);
            out.frequency = frequency_code(a.attribute->frequency);
            break;

        case material_frequency::material_texture:
        case material_frequency::mesh_texture_binding:
            out.kind = material_value_kind::texture;
            out.offset = u32(slot_for(layout, i32(i), material_slot_kind::texture_index).offset);
            out.uv_offset = u32(slot_for(layout, i32(i), material_slot_kind::attribute_descriptor).offset);
            out.frequency = frequency_code(a.uv->frequency);
            out.channel = channel_code(a.sample->swizzle.components[0]);
            out.sampler = palette_index(a.sample->sampler);
            if (!a.sample->transform.is_identity(a.format.component_count()))
                out.transform = u32(slot_for(layout, i32(i), material_slot_kind::sample_transform).offset);
            break;
        }
    }
    if (!out.can_cut_out() || r.type->opacity_cutoff_attribute.empty())
        return out;

    // A cutoff is a threshold, so it has to be one value for the instance: sourced from a texture or a mesh attribute, it is ignored.
    for (auto i = 0; i < r.attributes.size(); ++i)
    {
        auto const& a = r.attributes[i];
        if (a.name != r.type->opacity_cutoff_attribute)
            continue;
        auto const constant = a.frequency == material_frequency::material_type
                           || a.frequency == material_frequency::material
                           || a.frequency == material_frequency::mesh_instance;
        if (constant)
            out.cutoff = u32(slot_for(layout, i32(i), material_slot_kind::constant).offset);
        else
            CC_LOG_WARNING("material type '{}' resolved its opacity cutoff '{}' from a texture or a mesh attribute, "
                           "which a "
                           "threshold cannot be; the cutout falls back to coverage",
                           r.type->name, a.name);
    }
    return out;
}

/// Where attribute `name` of `r` lives in `layout`, read as one factor of the emission; `none` where `name` is empty.
///
/// Unlike the opacity, a value at `material_type` frequency counts: the signature's default is a real emission.
/// A default of zero is what keeps an instance from qualifying as a light at all.
[[nodiscard]] material_emission_factor emission_factor_of(resolved_material const& r,
                                                          material_parameter_layout const& layout,
                                                          cc::string_view name)
{
    auto out = material_emission_factor();
    if (name.empty())
        return out;

    for (auto i = 0; i < r.attributes.size(); ++i)
    {
        auto const& a = r.attributes[i];
        if (a.name != name)
            continue;

        switch (a.frequency)
        {
        case material_frequency::material_type:
        case material_frequency::material:
        case material_frequency::mesh_instance:
            out.kind = material_value_kind::constant;
            out.offset = u32(slot_for(layout, i32(i), material_slot_kind::constant).offset);
            break;

        case material_frequency::mesh_attribute:
            out.kind = material_value_kind::attribute;
            out.offset = u32(slot_for(layout, i32(i), material_slot_kind::attribute_descriptor).offset);
            out.frequency = frequency_code(a.attribute->frequency);
            break;

        case material_frequency::material_texture:
        case material_frequency::mesh_texture_binding:
            out.kind = material_value_kind::texture;
            out.offset = u32(slot_for(layout, i32(i), material_slot_kind::texture_index).offset);
            out.uv_offset = u32(slot_for(layout, i32(i), material_slot_kind::attribute_descriptor).offset);
            out.frequency = frequency_code(a.uv->frequency);
            for (auto c = 0; c < 3; ++c)
                out.channels[c] = channel_code(a.sample->swizzle.components[c]);
            out.sampler = palette_index(a.sample->sampler);
            if (!a.sample->transform.is_identity(a.format.component_count()))
                out.transform = u32(slot_for(layout, i32(i), material_slot_kind::sample_transform).offset);
            break;
        }
    }
    return out;
}

/// Where `r`'s emission lives in `layout`, as its type declares it.
[[nodiscard]] material_emission emission_of(resolved_material const& r, material_parameter_layout const& layout)
{
    if (!r.type->declares_emission())
        return {};
    return {.color = emission_factor_of(r, layout, r.type->emission_color_attribute),
            .scale = emission_factor_of(r, layout, r.type->emission_scale_attribute)};
}

/// The header every generated source of one permutation opens with: what it is, what it requires, and the modules it joins.
/// `extra_use` is one more module the stages join, or empty.
[[nodiscard]] cc::string source_header(resolved_material const& r,
                                       geometry_kind kind,
                                       cc::string_view requires_,
                                       cc::span<cc::string_view const> extra_uses = {})
{
    auto src = cc::string();
    cc::format_append(src, "// generated from material type '{}' — do not edit\n", r.type->name);
    src += requires_;
    src += "\nuse material\nuse openpbr\n";
    if (kind == geometry_kind::quadrics)
        src += "use quadric\n";
    for (auto const use : extra_uses)
        cc::format_append(src, "use {}\n", use);
    src += "use slug\nuse tracer\n\n";
    return src;
}

/// The material itself, which every source of a permutation shares: the `sv_supplied_*` constants, an attribute
/// function per attribute, and `sv_evaluate_material`.
/// Hands back what a stage passes as `supplied_tangent_frame`.
[[nodiscard]] cc::string material_body(resolved_material const& r,
                                       material_parameter_layout const& layout,
                                       cc::string& supplied_frame,
                                       body_spelling const& spelling)
{
    auto src = cc::string();

    // Whether anything actually supplied each attribute, as a compile-time constant per permutation.
    //
    // A default is not a value somebody chose, and for some attributes those two must not shade the same way: an unsupplied
    // tangent frame has to fall back to the geometric one rather than to the identity rotation, which points at object-space
    // +z and is a frame belonging to no surface.
    // The resolution knows the difference and the fragment does not, so it is spelled here — for every attribute rather than
    // for the ones that happen to care, which keeps this a property of the generator rather than a list of names in it.
    for (auto const& a : r.attributes)
        cc::format_append(src, "const sv_supplied_{} = {}\n", a.name,
                          a.frequency == material_frequency::material_type ? "false" : "true");
    if (!r.attributes.empty())
        src += "\n";

    for (auto i = 0; i < r.attributes.size(); ++i)
    {
        src += attribute_function(r, layout, i32(i), spelling);
        src += "\n";
        src += at_uv_function(r, layout, i32(i), spelling);
        src += "\n";
    }

    src += parallax_function(r, layout, spelling);
    src += "\n";

    cc::format_append(src, "fun sv_evaluate_material(ctx: material.shading_context){{{}}} -> openpbr.surface:\n",
                      spelling.group());
    for (auto const& a : r.attributes)
        cc::format_append(src, "    let {} = sv_attribute_{}(ctx)\n", a.name, a.name);
    src += "    let mut surface = openpbr.default_surface()\n";
    cc::format_append(src, "\n    // --- {} ---\n", r.type->name);
    auto line_start = isize(0);
    auto const& fragment = r.type->shader;
    while (line_start < fragment.size())
    {
        auto line_end = line_start;
        while (line_end < fragment.size() && fragment[line_end] != '\n')
            ++line_end;
        auto const line = cc::string_view(fragment).subview(cc::start_end{.start = line_start, .end = line_end});
        if (!line.empty())
            cc::format_append(src, "    {}", line);
        src += "\n";
        line_start = line_end + 1;
    }

    // A type declaring its emission has it written here, after the fragment, from the declared attributes alone.
    // That is the value the light sampler reads as well, so the two strategies weighed against each other see one emission.
    // A traced spelling samples a texture at level 0, the level `tracer.emission_factor` reads too; a raster pixel's level is no light strategy.
    if (r.type->declares_emission())
    {
        src += "\n    // --- the declared emission ---\n";
        cc::format_append(src, "    surface.emission_color = max(float3(0.0), {})\n", r.type->emission_color_attribute);
        if (r.type->emission_scale_attribute.empty())
            src += "    surface.emission_luminance = 1.0\n";
        else
            cc::format_append(src, "    surface.emission_luminance = max(0.0, {})\n", r.type->emission_scale_attribute);
    }
    src += "    return surface\n\n";

    // The tangent frame is the one supplied attribute the shading itself asks after, and a type that declares none supplies none.
    supplied_frame = cc::string("false");
    for (auto const& a : r.attributes)
        if (a.name == "tangent_frame")
            supplied_frame = "sv_supplied_tangent_frame";
    return src;
}

/// The hit group of one permutation; `generate_material_shader`'s header says what it holds.
[[nodiscard]] cc::string generate_hit_group(resolved_material const& r,
                                            material_parameter_layout const& layout,
                                            geometry_kind kind,
                                            bool can_cut_out)
{
    auto const procedural = kind == geometry_kind::quadrics;

    auto src = source_header(r, kind, "require raytracing_pipeline\n");

    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, traced_spelling);

    if (procedural)
    {
        src += "@intersection fun sv_intersection(b: procedural_box){tracer.traced, tracer.bindless} -> "
               "report[tracer.quadric_attributes]:\n"
               "    return tracer.intersect_quadric(b)\n\n";
        cc::format_append(src,
                          "@closest_hit fun sv_closest_hit(h: procedural_hit[tracer.quadric_attributes], p: mut "
                          "tracer.surface_payload){{tracer.traced, tracer.bindless, slug.tables}}:\n"
                          "    let ctx = tracer.quadric_context(h)\n"
                          "    tracer.shade_quadric(h, mut p, sv_evaluate_material(ctx), {})\n\n",
                          supplied_frame);
        // The intersection is the whole row's, so a shadow ray meets the batch it traverses.
        src += "hit_group sv_material for tracer.path_rays:\n"
               "    geometry = .procedural\n"
               "    intersection = sv_intersection\n"
               "    surface = (closest_hit = sv_closest_hit)\n"
               "    occlusion = ()\n";
        return src;
    }

    cc::format_append(src,
                      "@closest_hit fun sv_closest_hit(h: triangle_hit, p: mut tracer.surface_payload){{tracer.traced, "
                      "tracer.bindless, slug.tables}}:\n"
                      "    let coned = tracer.cone_context(h, p)\n"
                      "    let ctx = sv_parallax(coned, tracer.hit_geometry_of(h, coned))\n"
                      "    tracer.shade_triangle(h, mut p, ctx, sv_evaluate_material(ctx), {})\n\n",
                      supplied_frame);

    if (!can_cut_out)
    {
        src += "hit_group sv_material for tracer.path_rays:\n"
               "    surface = (closest_hit = sv_closest_hit)\n"
               "    occlusion = ()\n";
        return src;
    }

    // The cutout test twice, since an any hit takes the payload of the one ray type its record serves.
    // Neither reads the material's code: opacity comes through the instance's record, the same for every material.
    // Each draws from its payload: a surface ray from the path's stream as the ray left, or none for a guide ray,
    // and a shadow ray from the seed its caller wrote.
    src += "@any_hit fun sv_any_hit(c: triangle_candidate, p: mut tracer.surface_payload){tracer.traced, "
           "tracer.bindless} -> hit_decision:\n"
           "    return tracer.surface_cutout(c, p)\n\n";
    src += "@any_hit fun sv_shadow_any_hit(c: triangle_candidate, p: mut tracer.shadow_payload){tracer.traced, "
           "tracer.bindless} -> hit_decision:\n"
           "    return tracer.cutout(c, p.seed, tracer.candidate_opacity(c))\n\n";
    src += "hit_group sv_material for tracer.path_rays:\n"
           "    surface = (closest_hit = sv_closest_hit, any_hit = sv_any_hit)\n"
           "    occlusion = (any_hit = sv_shadow_any_hit)\n";
    return src;
}

/// The wavefront's shade kernel of one permutation: `sv_shade`, over this permutation's range of the sorted hits.
[[nodiscard]] cc::string generate_shade_kernel(resolved_material const& r,
                                               material_parameter_layout const& layout,
                                               geometry_kind kind)
{
    // The tracer's acceleration structure is in the group this lists, and it needs the pipeline wherever a device grants one.
    auto src = source_header(r, kind, "require ray_query\nrequire raytracing_pipeline\n");
    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, traced_spelling);

    src += "@compute(64) fun sv_shade(@thread_id id: int3){tracer.traced, tracer.bindless, slug.tables, "
           "tracer.wavefront_step}:\n"
           "    let slot = tracer.shade_slot(tracer.thread_index(id))\n"
           "    if slot == tracer.no_slot => return\n";
    if (kind == geometry_kind::quadrics)
        cc::format_append(src,
                          "    let ctx = tracer.stored_quadric_context(slot)\n"
                          "    tracer.shade_stored_quadric(slot, sv_evaluate_material(ctx), {})\n",
                          supplied_frame);
    else
        cc::format_append(src,
                          "    let coned = tracer.stored_triangle_context(slot)\n"
                          "    let ctx = sv_parallax(coned, tracer.stored_hit_geometry(slot, coned))\n"
                          "    tracer.shade_stored_triangle(slot, ctx, sv_evaluate_material(ctx), {})\n",
                          supplied_frame);
    return src;
}

/// The raster path's pixel stages of one triangle permutation, over the triangle module `raster`'s vertex stage drew:
/// `sv_raster`, lit without tracing, and `sv_gbuffer`, the hybrid's thin G-buffer.
///
/// The draw is indexed, so a pixel learns its triangle from `@primitive_id`, which is why it requires `primitive_index`.
/// The cutout reads the instance's opacity record through `tracer.instance_opacity`, the reader a hit's any-hit cuts through.
/// So a pixel cuts what a hit does wherever the type's cutoff is above 0; coverage, a cutoff of 0, as `raster.is_cut` says.
/// The type's declared occlusion reaches `raster.shade` the same way, and 1 where it declares none.
[[nodiscard]] cc::string generate_raster_pixel(resolved_material const& r,
                                               material_parameter_layout const& layout,
                                               material_opacity const& opacity)
{
    cc::string_view const uses[] = {"raster"};
    auto src = source_header(r, geometry_kind::triangles, "require primitive_index\n", uses);
    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, raster_spelling);

    auto const opening = [&](cc::string_view entry, cc::string_view targets)
    {
        cc::format_append(src,
                          "@pixel fun {}(p: raster.varyings, @primitive_id primitive: int){{raster.drawn, "
                          "tracer.bindless, slug.tables}} -> {}:\n"
                          "    let ctx = raster.pixel_context(p, primitive as uint)\n",
                          entry, targets);
        if (opacity.can_cut_out())
            src += "    if raster.is_cut(p, ctx) => discard\n";
    };
    opening("sv_raster", "raster.targets");
    auto const occlusion = r.type->occlusion_attribute.empty()
                             ? cc::string("1.0")
                             : cc::format("sv_attribute_{}(ctx)", r.type->occlusion_attribute);
    cc::format_append(src, "    return raster.shade(p, ctx, sv_evaluate_material(ctx), {}, {})\n\n", supplied_frame,
                      occlusion);
    opening("sv_gbuffer", "raster.thin_targets");
    cc::format_append(src, "    return raster.thin(p, ctx, sv_evaluate_material(ctx), {})\n", supplied_frame);
    return src;
}

/// The bound raster mode's pixel stage of one permutation, over `raster_bound_pass.sgl`'s vertex stage: `sv_raster_bound`.
///
/// The material body is spelled `bound`, so it reads the pools of `raster_bound.bound` and lists no bindless table.
/// An indexed draw's pixel learns its triangle from `@primitive_id`, as the raster path's does.
/// A `pulled` one, `sv_raster_bound_pulled`, reads the flat triangle its vertex stage wrote, and so needs no `primitive_index`.
/// A quadric permutation's pixel solves its primitive along its camera ray over the box `bound_quadric_vs` drew, as the
/// raster path's does; it reads no triangle, so `pulled` changes only its entry's name.
/// No cutout yet: the opacity record is read through `tracer.instance_opacity`, which reads a bindless table.
[[nodiscard]] cc::string generate_bound_raster_pixel(resolved_material const& r,
                                                     material_parameter_layout const& layout,
                                                     geometry_kind kind,
                                                     bool pulled)
{
    cc::string_view const uses[] = {"raster", "raster_bound"};
    auto const triangles = kind == geometry_kind::triangles;
    auto src = source_header(r, kind, triangles && !pulled ? "require primitive_index\n" : "", uses);

    // The material's textures and their samplers, a group of its own beside the pools: group 1 of the bound mode.
    auto const textures = texture_count(layout);
    auto spelling = bound_spelling;
    spelling.textured = textures > 0;
    if (spelling.textured)
    {
        src += "/// The material's textures, in the order of its texture slots, each with its own sampler.\nbinding "
               "sv_textures:\n";
        for (auto k = 0; k < textures; ++k)
            cc::format_append(src, "    t{0}: texture_2d[float4]\n    s{0}: sampler\n", k);
        src += "\n";
    }

    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, spelling);

    // The decal atlas is group 1 of every bound pixel stage, and the material's textures group 2 where it has any.
    auto const groups = spelling.textured ? cc::string_view("raster_bound.bound, slug.tables, sv_textures")
                                          : cc::string_view("raster_bound.bound, slug.tables");
    auto const occlusion = r.type->occlusion_attribute.empty()
                             ? cc::string("1.0")
                             : cc::format("sv_attribute_{}(ctx)", r.type->occlusion_attribute);
    if (!triangles)
    {
        cc::format_append(src,
                          "@pixel fun {}(p: raster_bound.quadric_varyings){{{}}} -> raster_bound.quadric_targets:\n"
                          "    let hit = raster_bound.quadric_pixel_of(p)\n"
                          "    if not hit.valid => discard\n"
                          "    let ctx = raster_bound.quadric_context_of(p)\n"
                          "    return raster_bound.shade_quadric(p, hit, sv_evaluate_material(ctx), {}, {})\n",
                          pulled ? "sv_raster_bound_pulled" : "sv_raster_bound", groups, supplied_frame, occlusion);
        return src;
    }
    if (pulled)
        cc::format_append(src,
                          "@pixel fun sv_raster_bound_pulled(p: raster_bound.varyings){{{}}} -> raster_bound.targets:\n"
                          "    let ctx = raster_bound.pixel_context(p, p.primitive)\n",
                          groups);
    else
        cc::format_append(src,
                          "@pixel fun sv_raster_bound(p: raster_bound.varyings, @primitive_id primitive: int){{{}}} "
                          "-> raster_bound.targets:\n"
                          "    let ctx = raster_bound.pixel_context(p, primitive as uint)\n",
                          groups);
    cc::format_append(src, "    return raster_bound.shade(p, ctx, sv_evaluate_material(ctx), {}, {})\n", supplied_frame,
                      occlusion);
    return src;
}

/// The raster path's pixel stages of one quadric permutation, over the box `raster.quadric_vertex_of` drew: `sv_raster` and `sv_gbuffer`.
///
/// A box is no surface, so each pixel solves its primitive along its camera ray, discards a miss, and writes the surface's depth.
/// A quadric cuts nothing out, as its hit group has no any-hit to cut with.
[[nodiscard]] cc::string generate_quadric_raster_pixel(resolved_material const& r, material_parameter_layout const& layout)
{
    cc::string_view const uses[] = {"raster"};
    auto src = source_header(r, geometry_kind::quadrics, "", uses);
    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, raster_spelling);

    auto const opening = [&](cc::string_view entry, cc::string_view targets)
    {
        cc::format_append(src,
                          "@pixel fun {}(p: raster.quadric_varyings){{raster.drawn, tracer.bindless, slug.tables}} -> "
                          "{}:\n"
                          "    let hit = raster.quadric_pixel_of(p)\n"
                          "    if not hit.valid => discard\n"
                          "    let ctx = raster.quadric_context_of(p)\n",
                          entry, targets);
    };
    opening("sv_raster", "raster.quadric_targets");
    auto const occlusion = r.type->occlusion_attribute.empty()
                             ? cc::string("1.0")
                             : cc::format("sv_attribute_{}(ctx)", r.type->occlusion_attribute);
    cc::format_append(src, "    return raster.shade_quadric(p, hit, sv_evaluate_material(ctx), {}, {})\n\n",
                      supplied_frame, occlusion);
    opening("sv_gbuffer", "raster.quadric_thin_targets");
    cc::format_append(src, "    return raster.thin_quadric(p, hit, sv_evaluate_material(ctx), {})\n", supplied_frame);
    return src;
}

/// The hybrid's forward pixel stage of one quadric permutation: `sv_hybrid` over `hybrid_quadric_vs`, as the raster stage solves it.
[[nodiscard]] cc::string generate_quadric_hybrid_pixel(resolved_material const& r, material_parameter_layout const& layout)
{
    cc::string_view const uses[] = {"hybrid", "raster"};
    auto src = source_header(r, geometry_kind::quadrics, "require ray_query\nrequire raytracing_pipeline\n", uses);
    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, raster_spelling);

    cc::format_append(src,
                      "@pixel fun sv_hybrid(p: raster.quadric_varyings){{tracer.traced, tracer.bindless, slug.tables, "
                      "hybrid.pass}} -> raster.quadric_targets:\n"
                      "    let hit = hybrid.quadric_pixel_of(p)\n"
                      "    if not hit.valid => discard\n"
                      "    let ctx = hybrid.quadric_context_of(p)\n"
                      "    let surface = sv_evaluate_material(ctx)\n"
                      "    let face = hybrid.quadric_face(p, hit, surface, {})\n"
                      "    let lit = hybrid.shade_face(float2(p.position.x, p.position.y), hit.world, hit.world, face, "
                      "surface, "
                      "{})\n"
                      "    return raster.with_surface_depth(lit, hybrid.quadric_depth(hit))\n",
                      supplied_frame, supplied_frame);
    return src;
}

/// The hybrid's forward pixel stage of one triangle permutation: `sv_hybrid`, over the vertex stage of hybrid_pass.sgl.
///
/// `sv_raster` with `tracer.traced` in place of `raster.drawn`, lit by `hybrid.shade`, which traces its shadow rays inline.
/// Baked occlusion does not reach it, since the environment's own shadow ray stands for it.
[[nodiscard]] cc::string generate_hybrid_pixel(resolved_material const& r,
                                               material_parameter_layout const& layout,
                                               material_opacity const& opacity)
{
    cc::string_view const uses[] = {"hybrid", "raster"};
    auto src = source_header(r, geometry_kind::triangles,
                             "require primitive_index\nrequire ray_query\nrequire raytracing_pipeline\n", uses);
    auto supplied_frame = cc::string();
    src += material_body(r, layout, supplied_frame, raster_spelling);

    src += "@pixel fun sv_hybrid(p: raster.varyings, @primitive_id primitive: int){tracer.traced, tracer.bindless, "
           "slug.tables, hybrid.pass} -> raster.targets:\n"
           "    let ctx = hybrid.pixel_context(p, primitive as uint)\n";
    if (opacity.can_cut_out())
        src += "    if hybrid.is_cut(p, ctx) => discard\n";
    // The face and the shading are called from here rather than through `hybrid.shade`, which keeps the inlining one level shallower.
    cc::format_append(src,
                      "    let surface = sv_evaluate_material(ctx)\n"
                      "    let face = hybrid.pixel_face(p, ctx, surface, {})\n"
                      "    return hybrid.shade_face(float2(p.position.x, p.position.y), p.world, p.previous_world, "
                      "face, surface, {})\n",
                      supplied_frame, supplied_frame);
    return src;
}
} // namespace

cc::string sgl_palette_sampler(sg::sampler const& s)
{
    auto const address = [](sg::sampler_address_mode m) -> cc::string_view
    {
        switch (m)
        {
        case sg::sampler_address_mode::repeat:
            return "repeat";
        case sg::sampler_address_mode::mirror_repeat:
            return "mirror";
        case sg::sampler_address_mode::clamp_edge:
            return "clamp";
        }
        return "repeat";
    };
    auto const filter = s.mag_filter == sg::sampler_filter::nearest ? cc::string_view("nearest") : "linear";
    return cc::format("palette_{}_{}_{}", filter, address(s.address_u), address(s.address_v));
}

u32 palette_index(sg::sampler const& s)
{
    auto const address = [](sg::sampler_address_mode m) -> u32
    {
        switch (m)
        {
        case sg::sampler_address_mode::repeat:
            return 0;
        case sg::sampler_address_mode::mirror_repeat:
            return 1;
        case sg::sampler_address_mode::clamp_edge:
            return 2;
        }
        return 0;
    };
    auto const filter = s.mag_filter == sg::sampler_filter::nearest ? u32(0) : u32(1);
    return filter * 9 + address(s.address_u) * 3 + address(s.address_v);
}

cc::hash128 material_shader_key(cc::hash128 permutation_key, material_shader_options const& opts)
{
    auto& b = cc::byte_stream_builder::thread_local_scratch();
    b.add_pod(permutation_key);
    b.add_pod(opts.kind);
    return cc::hash128::create(b.written_bytes(), impl::material_permutation_hash_seed);
}

cc::string_view sgl_type_of(attribute_format format)
{
    if (!format.is_scalar() && !format.is_vector())
        return {}; // a matrix has no settled raw-buffer layout here yet

    auto const scalar = [&]() -> cc::string_view
    {
        switch (format.scalar)
        {
        case scalar_type::f32:
            return "float";
        case scalar_type::i32:
            return "int";
        case scalar_type::u32:
            return "uint";
        default:
            return {};
        }
    }();
    if (scalar.empty())
        return {};

    switch (format.component_count())
    {
    case 1:
        return scalar;
    case 2:
        return scalar == "float" ? "float2" : (scalar == "int" ? "int2" : "uint2");
    case 3:
        return scalar == "float" ? "float3" : (scalar == "int" ? "int3" : "uint3");
    case 4:
        return scalar == "float" ? "float4" : (scalar == "int" ? "int4" : "uint4");
    default:
        return {};
    }
}

generated_material_shader generate_material_shader(resolved_material const& r, material_shader_options const& opts)
{
    CC_ASSERT(r.type != nullptr, "a resolved material names its type");

    for (auto const& a : r.attributes)
        CC_ASSERT(!sgl_type_of(a.format).empty(), "a material attribute must be a scalar or vector of f32 / i32 / "
                                                  "u32");

    auto layout = build_layout(r);
    auto const opacity = opacity_of(r, layout);
    auto const emission = emission_of(r, layout);

    auto source = generate_hit_group(r, layout, opts.kind, opacity.can_cut_out());
    auto shade_source = generate_shade_kernel(r, layout, opts.kind);
    auto const triangles = opts.kind == geometry_kind::triangles;
    auto raster_source = triangles ? generate_raster_pixel(r, layout, opacity) : generate_quadric_raster_pixel(r, layout);
    auto hybrid_source = triangles ? generate_hybrid_pixel(r, layout, opacity) : generate_quadric_hybrid_pixel(r, layout);
    auto bound_source = generate_bound_raster_pixel(r, layout, opts.kind, false);
    auto bound_pulled_source = generate_bound_raster_pixel(r, layout, opts.kind, true);
    auto bound_samplers = cc::vector<sg::sampler>();
    for (auto const& s : layout.slots)
        if (s.kind == material_slot_kind::texture_index)
            bound_samplers.push_back(r.attributes[s.attribute_index].sample->sampler);
    // Read off the layout before it is moved into the result.
    auto const factor_of = [&](cc::string const& attribute)
    { return attribute.empty() ? material_emission_factor{} : emission_factor_of(r, layout, attribute); };
    // A display material reflects nothing, so what a secondary hit reads of it is black.
    auto const reflected = [&](cc::string const& attribute)
    { return r.type->display_only ? material_emission_factor{.kind = material_value_kind::zero} : factor_of(attribute); };
    auto const secondary = material_secondary{.base_color = reflected(r.type->base_color_attribute),
                                              .roughness = factor_of(r.type->roughness_attribute),
                                              .metalness = factor_of(r.type->metalness_attribute),
                                              .specular_weight = reflected(r.type->specular_weight_attribute),
                                              .transmission = factor_of(r.type->transmission_attribute),
                                              .thin_walled = factor_of(r.type->thin_walled_attribute),
                                              .tangent_frame = factor_of(r.type->tangent_frame_attribute)};
    return {.source = cc::move(source),
            .shade_source = cc::move(shade_source),
            .raster_source = cc::move(raster_source),
            .hybrid_source = cc::move(hybrid_source),
            .bound_source = cc::move(bound_source),
            .bound_pulled_source = cc::move(bound_pulled_source),
            .bound_samplers = cc::move(bound_samplers),
            .layout = cc::move(layout),
            .secondary = secondary,
            .opacity = opacity,
            .emission = emission,
            .key = material_shader_key(r.permutation_key, opts)};
}
} // namespace sv

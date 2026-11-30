#include "gltf_import.hh"

#include <babel-serializer/geometry/gltf.hh>
#include <clean-core/string/format.hh>
#include <typed-geometry/transform/homogeneous_transform.hh>

namespace
{
using namespace cc::primitive_defines;
namespace gltf = babel::gltf;

[[nodiscard]] tg::mat4f local_of(gltf::node const& n)
{
    return n.local_transform().to_mat();
}

/// The weights of a vertex, from whichever of glTF's layouts the accessor uses.
[[nodiscard]] cc::result<cc::vector<tg::vec4f>> read_weights(gltf::accessor_view const& view)
{
    auto out = cc::vector<tg::vec4f>();
    if (view.component == gltf::component_type::f32)
        return view.read_elements<tg::vec4f>();
    if (!view.normalized || (view.component != gltf::component_type::u8 && view.component != gltf::component_type::u16))
        return cc::error("gltf import: weights must be f32, or normalized u8 or u16");
    out.reserve(view.count);
    for (auto i = i64(0); i < view.count; ++i)
    {
        auto const e = view.element(i);
        auto w = tg::vec4f::zero;
        for (auto k = 0; k < 4; ++k)
        {
            if (view.component == gltf::component_type::u8)
                w[k] = float(u8(e[k])) / 255.f;
            else
            {
                auto v = u16(0);
                cc::memcpy(&v, e.data() + 2 * k, 2);
                w[k] = float(v) / 65535.f;
            }
        }
        out.push_back(w);
    }
    return out;
}

[[nodiscard]] cc::result<cc::vector<cc::fixed_array<u16, 4>>> read_joints(gltf::accessor_view const& view)
{
    if (view.component != gltf::component_type::u8 && view.component != gltf::component_type::u16)
        return cc::error("gltf import: joints must be u8 or u16");
    auto out = cc::vector<cc::fixed_array<u16, 4>>();
    out.reserve(view.count);
    for (auto i = i64(0); i < view.count; ++i)
    {
        auto const e = view.element(i);
        auto j = cc::fixed_array<u16, 4>{0, 0, 0, 0};
        for (auto k = 0; k < 4; ++k)
        {
            if (view.component == gltf::component_type::u8)
                j[k] = u16(u8(e[k]));
            else
                cc::memcpy(&j[k], e.data() + 2 * k, 2);
        }
        out.push_back(j);
    }
    return out;
}

template <class T>
[[nodiscard]] cc::result<cc::vector<T>> read_f32(gltf::data const& doc, gltf::accessor_index a, isize count, T fallback)
{
    if (a == gltf::accessor_index::invalid)
        return cc::vector<T>::create_filled(count, fallback);
    auto view = doc.view_of(a);
    if (view.has_error())
        return cc::error(view.error().to_string());
    if (view.value().component != gltf::component_type::f32)
        return cc::error("gltf import: positions, normals and uvs must be f32");
    return view.value().read_elements<T>();
}

struct importer
{
    gltf::data const& doc;
    sanim::gltf_import_options const& options;
    sanim::model result;

    cc::vector<i32> parent_of;        // a node's parent, -1 for a root
    cc::vector<i32> joint_of_node;    // a node's joint in the skeleton, -1 for none
    cc::vector<i32> skeleton_of_skin; // the skin's joint list, as skeleton indices
    cc::vector<i32> material_of;      // a glTF material's index in the mesh's, -1 until used

    [[nodiscard]] bool is_skipped(gltf::node const& n) const
    {
        for (auto const name : options.skip_nodes)
            if (n.name == name)
                return true;
        return false;
    }

    /// The skeleton: the skin's joints, parents first, in the order a walk of the scene meets them.
    void build_skeleton(gltf::skin const& skin)
    {
        auto const node_count = doc.nodes.size();
        parent_of = cc::vector<i32>::create_filled(node_count, -1);
        for (auto i = isize(0); i < node_count; ++i)
            for (auto const c : doc.children_of(doc.nodes[i]))
                parent_of[int(c)] = i32(i);
        joint_of_node = cc::vector<i32>::create_filled(node_count, -1);

        auto is_joint = cc::vector<bool>::create_filled(node_count, false);
        for (auto const j : doc.joints_of(skin))
            is_joint[int(j)] = true;

        auto inverse_binds = cc::vector<tg::mat4f>();
        if (auto const view = doc.view_of(skin.inverse_bind_matrices); view.has_value())
            inverse_binds = view.value().read_elements<tg::mat4f>().value_or(cc::vector<tg::mat4f>());
        auto const ibm_of_node = [&](isize node) -> tg::mat4f
        {
            auto const joints = doc.joints_of(skin);
            for (auto k = isize(0); k < joints.size(); ++k)
                if (int(joints[k]) == node && k < inverse_binds.size())
                    return inverse_binds[k];
            return tg::mat4f::identity;
        };

        // depth first from the roots, so a joint is met after every joint above it
        auto stack = cc::vector<i32>();
        for (auto i = isize(node_count); i-- > 0;)
            if (parent_of[i] < 0)
                stack.push_back(i32(i));
        while (!stack.empty())
        {
            auto const n = stack.pop_back();
            auto const& node = doc.nodes[n];
            if (is_joint[n])
            {
                // the nearest joint above, and what the nodes in between put this one under
                auto offset = tg::mat4f::identity;
                auto parent_joint = -1;
                for (auto a = parent_of[n]; a >= 0; a = parent_of[a])
                {
                    if (joint_of_node[a] >= 0)
                    {
                        parent_joint = joint_of_node[a];
                        break;
                    }
                    offset = local_of(doc.nodes[a]) * offset;
                }
                joint_of_node[n] = i32(result.skeleton.joints.size());
                result.skeleton.joints.push_back(
                    {.name = node.name,
                     .parent = parent_joint,
                     .offset = offset,
                     .rest = {.translation = node.has_matrix ? tg::vec3f::zero : node.translation,
                              .rotation = node.rotation.normalized(),
                              .scale = node.scale},
                     .inverse_bind = ibm_of_node(n)});
            }
            auto const children = doc.children_of(node);
            for (auto c = children.size(); c-- > 0;)
                stack.push_back(i32(int(children[c])));
        }

        for (auto const j : doc.joints_of(skin))
            skeleton_of_skin.push_back(joint_of_node[int(j)]);
    }

    void build_clips()
    {
        for (auto const& anim : doc.animations)
        {
            auto c = sanim::clip{.name = anim.name};
            auto const samplers = doc.samplers_of(anim);
            for (auto const& ch : doc.channels_of(anim))
            {
                if (ch.node == gltf::node_index::invalid || joint_of_node[int(ch.node)] < 0)
                    continue;
                auto path = sanim::channel_path::rotation;
                if (ch.path == gltf::animation_path::translation)
                    path = sanim::channel_path::translation;
                else if (ch.path == gltf::animation_path::scale)
                    path = sanim::channel_path::scale;
                else if (ch.path != gltf::animation_path::rotation)
                    continue;
                auto const& smp = samplers[ch.sampler];
                auto const in = doc.view_of(smp.input);
                auto const out = doc.view_of(smp.output);
                if (in.has_error() || out.has_error() || out.value().component != gltf::component_type::f32)
                    continue;
                auto times = in.value().read_elements<f32>();
                if (times.has_error() || times.value().empty())
                    continue;
                auto t = sanim::track{.joint = joint_of_node[int(ch.node)],
                                      .path = path,
                                      .interpolation = smp.interpolation == gltf::interpolation::step
                                                         ? sanim::interpolation::step
                                                         : sanim::interpolation::linear,
                                      .times = cc::move(times.value())};
                auto const per_key = smp.interpolation == gltf::interpolation::cubic_spline ? 3 : 1;
                auto const middle = per_key == 3 ? 1 : 0; // a cubic spline's value sits between its tangents
                auto const& view = out.value();
                for (auto k = isize(0); k < t.times.size(); ++k)
                {
                    auto const index = k * per_key + middle;
                    if (index >= view.count)
                        break;
                    auto v = tg::vec4f::zero;
                    auto const e = view.element(index);
                    cc::memcpy(&v, e.data(), path == sanim::channel_path::rotation ? 16 : 12);
                    t.values.push_back(v);
                }
                if (t.values.size() != t.times.size())
                    continue;
                c.duration = cc::max(c.duration, t.times.back());
                c.tracks.push_back(cc::move(t));
            }
            result.clips.push_back(cc::move(c));
        }
    }

    [[nodiscard]] u16 material_index(gltf::material_index m)
    {
        if (material_of.empty())
            material_of = cc::vector<i32>::create_filled(doc.materials.size() + 1, -1);
        auto const slot = m == gltf::material_index::invalid ? doc.materials.size() : isize(int(m));
        if (material_of[slot] < 0)
        {
            auto mat = sanim::skinned_material();
            if (auto const* src = doc.find(m); src != nullptr)
            {
                mat.name = src->name;
                mat.base_color = src->base_color_factor;
                if (auto const* tex = doc.find(src->base_color_texture.texture); tex != nullptr)
                    if (auto const* img = doc.find(tex->source); img != nullptr && img->resolved)
                        mat.base_color_image = img->data;
            }
            material_of[slot] = i32(result.mesh.materials.size());
            result.mesh.materials.push_back(cc::move(mat));
        }
        return u16(material_of[slot]);
    }

    /// Appends the mesh of `node`: by its skin's weights where `rigid_joint` is -1, else moved wholly by that joint.
    /// `bind` takes the mesh's positions into the space the joint's skinning matrix expects.
    cc::result<cc::unit> add_mesh(gltf::node const& node, i32 rigid_joint, tg::mat4f const& bind)
    {
        auto const* mesh = doc.find(node.mesh);
        if (mesh == nullptr)
            return cc::unit{};
        auto const normal_matrix = bind; // rigid binds hold rotations and uniform scales
        for (auto const& prim : doc.primitives_of(*mesh))
        {
            if (prim.mode != gltf::primitive_mode::triangles)
                continue;
            auto const position_accessor = doc.find_attribute(prim, "POSITION");
            auto const* pa = doc.find(position_accessor);
            if (pa == nullptr)
                continue;
            auto const count = isize(pa->count);
            auto positions = read_f32<tg::vec3f>(doc, position_accessor, count, tg::vec3f::zero);
            auto normals = read_f32<tg::vec3f>(doc, doc.find_attribute(prim, "NORMAL"), count, tg::vec3f::zero);
            auto uvs = read_f32<tg::vec2f>(doc, doc.find_attribute(prim, "TEXCOORD_0"), count, tg::vec2f::zero);
            if (positions.has_error() || normals.has_error() || uvs.has_error())
                return cc::error(cc::format("gltf import: mesh '{}': {}", mesh->name,
                                            positions.has_error() ? positions.error().to_string()
                                            : normals.has_error() ? normals.error().to_string()
                                                                  : uvs.error().to_string()));

            auto joints = cc::vector<cc::fixed_array<u16, 4>>();
            auto weights = cc::vector<tg::vec4f>();
            if (rigid_joint < 0)
            {
                auto const jv = doc.view_of(doc.find_attribute(prim, "JOINTS_0"));
                auto const wv = doc.view_of(doc.find_attribute(prim, "WEIGHTS_0"));
                if (jv.has_error() || wv.has_error())
                    return cc::error(
                        cc::format("gltf import: skinned mesh '{}' has no JOINTS_0 and WEIGHTS_0", mesh->name));
                auto j = read_joints(jv.value());
                auto w = read_weights(wv.value());
                if (j.has_error() || w.has_error())
                    return cc::error(cc::format("gltf import: mesh '{}': {}", mesh->name,
                                                j.has_error() ? j.error().to_string() : w.error().to_string()));
                joints = cc::move(j.value());
                weights = cc::move(w.value());
                if (joints.size() != count || weights.size() != count)
                    return cc::error(cc::format("gltf import: mesh '{}' has {} positions but {} joints and {} weights",
                                                mesh->name, count, joints.size(), weights.size()));
            }

            auto const material = material_index(prim.material);
            auto const first = u32(result.mesh.vertices.size());
            for (auto i = isize(0); i < count; ++i)
            {
                auto v = sanim::skinned_vertex{.uv = uvs.value()[i], .material = material};
                auto const p = positions.value()[i];
                auto const n = normals.value()[i];
                auto const bp = bind * tg::vec4f(p[0], p[1], p[2], 1.f);
                auto const bn = normal_matrix * tg::vec4f(n[0], n[1], n[2], 0.f);
                v.position = tg::pos3f(bp[0], bp[1], bp[2]);
                v.normal = tg::vec3f(bn[0], bn[1], bn[2]).normalized();
                if (rigid_joint >= 0)
                {
                    v.joints = {u16(rigid_joint), 0, 0, 0};
                    v.weights = tg::vec4f(1, 0, 0, 0);
                }
                else
                {
                    auto sum = 0.f;
                    for (auto k = 0; k < 4; ++k)
                    {
                        auto const skin_joint = isize(joints[i][k]);
                        auto const w = weights[i][k];
                        if (w > 0.f && skin_joint >= skeleton_of_skin.size())
                            return cc::error(cc::format("gltf import: mesh '{}' names joint {} of a skin of {}",
                                                        mesh->name, skin_joint, skeleton_of_skin.size()));
                        v.joints[k] = w > 0.f ? u16(skeleton_of_skin[skin_joint]) : u16(0);
                        v.weights[k] = w;
                        sum += w;
                    }
                    if (sum > 0.f)
                        v.weights = v.weights / sum;
                }
                result.mesh.vertices.push_back(v);
            }

            if (prim.indices != gltf::accessor_index::invalid)
            {
                auto indices = doc.read_indices(prim);
                if (indices.has_error())
                    return cc::error(indices.error().to_string());
                for (auto const index : indices.value())
                    result.mesh.indices.push_back(first + index);
            }
            else
                for (auto i = isize(0); i < count; ++i)
                    result.mesh.indices.push_back(first + u32(i));
        }
        return cc::unit{};
    }

    cc::result<cc::unit> build_mesh(gltf::skin_index used_skin)
    {
        // walk the default scene (or every root), carrying the transform below the nearest joint
        struct visit
        {
            i32 node = 0;
            i32 joint = -1;
            tg::mat4f below_joint = tg::mat4f::identity;
        };
        auto stack = cc::vector<visit>();
        auto const* scene = doc.find(doc.default_scene);
        if (scene == nullptr && !doc.scenes.empty())
            scene = &doc.scenes[0];
        if (scene != nullptr)
            for (auto const r : doc.nodes_of(*scene))
                stack.push_back({.node = int(r)});
        else
            for (auto i = isize(0); i < doc.nodes.size(); ++i)
                if (parent_of[i] < 0)
                    stack.push_back({.node = i32(i)});

        while (!stack.empty())
        {
            auto const at = stack.pop_back();
            auto const& node = doc.nodes[at.node];
            if (is_skipped(node))
                continue;
            auto joint = at.joint;
            auto below = at.below_joint;
            if (joint_of_node[at.node] >= 0)
            {
                joint = joint_of_node[at.node];
                below = tg::mat4f::identity;
            }
            else
                below = below * local_of(node);

            if (node.mesh != gltf::mesh_index::invalid)
            {
                if (node.skin == used_skin)
                {
                    CC_RETURN_IF_ERROR(add_mesh(node, -1, tg::mat4f::identity));
                }
                else if (joint >= 0 && node.skin == gltf::skin_index::invalid)
                {
                    // moved by the joint's skinning matrix, model * inverse bind, so into bind space first
                    auto const bind = result.skeleton.joints[joint].inverse_bind.inverse() * below;
                    CC_RETURN_IF_ERROR(add_mesh(node, joint, bind));
                }
            }
            for (auto const c : doc.children_of(node))
                stack.push_back({.node = int(c), .joint = joint, .below_joint = below});
        }
        return cc::unit{};
    }
};
} // namespace

cc::result<sanim::model> sanim::load_gltf(babel::gltf::data const& doc, gltf_import_options const& options)
{
    if (doc.skins.empty())
        return cc::error("gltf import: the file has no skin");
    auto im = importer{.doc = doc, .options = options};
    im.build_skeleton(doc.skins[0]);
    im.build_clips();
    CC_RETURN_IF_ERROR(im.build_mesh(gltf::skin_index(0)));
    return cc::move(im.result);
}

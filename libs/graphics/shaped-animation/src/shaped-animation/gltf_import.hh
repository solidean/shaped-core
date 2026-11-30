#pragma once

#include <babel-serializer/fwd.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/error/result.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-animation/animation.hh>
#include <shaped-animation/fwd.hh>
#include <shaped-animation/skinning.hh>

/// What load_gltf leaves out of a model.
struct sanim::gltf_import_options
{
    /// Nodes whose meshes are left out, by name, together with every mesh below them: a rig's spare props.
    cc::span<cc::string_view const> skip_nodes;
};

/// A skeleton, the clips that move it, and one mesh bound to it.
struct sanim::model
{
    sanim::skeleton skeleton;
    cc::vector<sanim::clip> clips;
    sanim::skinned_mesh mesh;
};

namespace sanim
{
/// The first skin of `doc` as a model: its joints, every animation of them, and every mesh of the default scene bound to them.
/// A skinned mesh keeps its own binding; a mesh on a node below a joint is bound rigidly to the nearest one, as it hangs at rest.
/// Animated nodes that are not joints, morph targets and cubic-spline tangents are left out: such a clip moves its joints alone,
/// keyframe to keyframe.
/// Fails where `doc` has no skin, or where a mesh's vertices are not in a layout read here:
/// f32 positions, normals and uvs, u8 or u16 joints, and f32 or normalized u8 or u16 weights.
[[nodiscard]] cc::result<model> load_gltf(babel::gltf::data const& doc, gltf_import_options const& options = {});
} // namespace sanim

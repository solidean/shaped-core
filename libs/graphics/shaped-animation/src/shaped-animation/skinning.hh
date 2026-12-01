#pragma once

#include <clean-core/container/fixed_array.hh>
#include <clean-core/container/pinned_data.hh>
#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <shaped-animation/fwd.hh>
#include <typed-geometry/linalg/mat.hh>
#include <typed-geometry/linalg/pos.hh>
#include <typed-geometry/linalg/vec.hh>

// A mesh bound to a skeleton, and linear blend skinning on the CPU: each vertex moved by its joints' skinning matrices, weighted.

/// A vertex bound to up to four joints of a skeleton.
struct sanim::skinned_vertex
{
    tg::pos3f position = tg::pos3f::zero;
    tg::vec3f normal = tg::vec3f::zero;
    tg::vec2f uv = tg::vec2f::zero;
    /// Indices into the skeleton's joints.
    cc::fixed_array<u16, 4> joints = {0, 0, 0, 0};
    /// How much each of `joints` moves the vertex; they sum to 1.
    tg::vec4f weights = tg::vec4f(1, 0, 0, 0);
    /// Index into the mesh's materials.
    u16 material = 0;
};

/// What a material says about a surface's look, as far as a consumer without the file's shading needs.
struct sanim::skinned_material
{
    cc::string name;
    tg::vec4f base_color = tg::vec4f(1, 1, 1, 1);
    /// The encoded image (a PNG or JPEG) the base color is multiplied by at each vertex's uv; empty for none.
    cc::pinned_data<byte const> base_color_image;
};

/// Vertices bound to a skeleton, and their triangles, three indices each.
struct sanim::skinned_mesh
{
    cc::vector<sanim::skinned_vertex> vertices;
    cc::vector<u32> indices;
    cc::vector<sanim::skinned_material> materials;
};

/// A vertex where a pose put it.
struct sanim::posed_vertex
{
    tg::pos3f position = tg::pos3f::zero;
    /// Unit length, or zero where the vertex had none.
    tg::vec3f normal = tg::vec3f::zero;
};

namespace sanim
{
/// Each of `mesh`'s vertices moved by `skinning`, one matrix a joint of the skeleton it is bound to (skinning_matrices).
/// Normals move by each matrix's linear part, which is right for rotations and uniform scales, the case of every common rig.
[[nodiscard]] cc::vector<posed_vertex> skin(skinned_mesh const& mesh, cc::span<tg::mat4f const> skinning);
} // namespace sanim

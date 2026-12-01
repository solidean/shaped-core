#include "skinning.hh"

#include <clean-core/common/assert.hh>
#include <typed-geometry/linalg/linalg.hh>

cc::vector<sanim::posed_vertex> sanim::skin(skinned_mesh const& mesh, cc::span<tg::mat4f const> skinning)
{
    auto out = cc::vector<posed_vertex>();
    out.reserve(mesh.vertices.size());
    for (auto const& v : mesh.vertices)
    {
        auto blended = tg::mat4f::zero;
        for (auto k = 0; k < 4; ++k)
        {
            auto const w = v.weights[k];
            if (w == 0.f)
                continue;
            CC_ASSERT(isize(v.joints[k]) < skinning.size(), "a vertex names a joint the skinning has no matrix for");
            blended = blended + skinning[v.joints[k]] * w;
        }
        auto const p = blended * tg::vec4f(v.position[0], v.position[1], v.position[2], 1.f);
        auto const n = blended * tg::vec4f(v.normal[0], v.normal[1], v.normal[2], 0.f);
        auto const normal = tg::vec3f(n[0], n[1], n[2]);
        out.push_back({.position = tg::pos3f(p[0], p[1], p[2]), .normal = normal.normalized()});
    }
    return out;
}

#include "animation.hh"

#include <clean-core/common/assert.hh>
#include <clean-core/common/utility.hh>
#include <clean-core/record/domain.hh>
#include <typed-geometry/scalar/scalar.hh>
#include <typed-geometry/transform/homogeneous_transform.hh>

using namespace cc::primitive_defines;

namespace sanim
{
CC_REC_DEFINE_DOMAIN(g_rec_domain, "sanim");
}

tg::mat4f sanim::joint_transform::to_mat() const
{
    return tg::affine_transform3f::make_trs(translation, rotation.normalized(), scale).to_mat();
}

i32 sanim::skeleton::find(cc::string_view name) const
{
    for (auto i = isize(0); i < joints.size(); ++i)
        if (joints[i].name == name)
            return i32(i);
    return -1;
}

namespace
{
using namespace cc::primitive_defines;

[[nodiscard]] tg::quat_f as_quat(tg::vec4f v)
{
    return tg::quat_f(v[0], v[1], v[2], v[3]);
}

/// `a` towards `b` by `t`, along the shorter arc: a normalized lerp, which for the small steps between keyframes is a slerp to within rounding.
[[nodiscard]] tg::quat_f nlerp(tg::quat_f a, tg::quat_f b, float t)
{
    if (tg::dot(a, b) < 0.f)
        b = -b;
    return (a * (1.f - t) + b * t).normalized();
}

[[nodiscard]] tg::vec3f lerp3(tg::vec3f a, tg::vec3f b, float t)
{
    return a * (1.f - t) + b * t;
}

/// The track's value at `time`, which lies within the clip.
[[nodiscard]] tg::vec4f value_at(sanim::track const& t, float time, bool& is_rotation_out)
{
    is_rotation_out = t.path == sanim::channel_path::rotation;
    auto const n = t.times.size();
    if (n == 1 || time <= t.times[0])
        return t.values[0];
    if (time >= t.times[n - 1])
        return t.values[n - 1];
    // the last keyframe at or before `time`
    auto lo = isize(0);
    auto hi = n - 1;
    while (hi - lo > 1)
    {
        auto const mid = (lo + hi) / 2;
        if (t.times[mid] <= time)
            lo = mid;
        else
            hi = mid;
    }
    if (t.interpolation == sanim::interpolation::step)
        return t.values[lo];
    auto const span = t.times[hi] - t.times[lo];
    auto const f = span > 0.f ? (time - t.times[lo]) / span : 0.f;
    if (is_rotation_out)
    {
        auto const q = nlerp(as_quat(t.values[lo]), as_quat(t.values[hi]), f);
        return tg::vec4f(q[0], q[1], q[2], q[3]);
    }
    return t.values[lo] * (1.f - f) + t.values[hi] * f;
}
} // namespace

sanim::pose sanim::rest_pose(skeleton const& s)
{
    auto p = pose();
    p.locals.reserve(s.size());
    for (auto const& j : s.joints)
        p.locals.push_back(j.rest);
    return p;
}

sanim::pose sanim::sample(skeleton const& s, clip const& c, float time, bool looping)
{
    auto p = rest_pose(s);
    if (c.duration > 0.f)
    {
        if (looping)
        {
            time = time - c.duration * tg::floor(time / c.duration);
        }
        time = cc::clamp(time, 0.f, c.duration);
    }
    else
        time = 0.f;
    for (auto const& t : c.tracks)
    {
        if (t.joint < 0 || t.joint >= s.size() || t.times.empty())
            continue;
        auto is_rotation = false;
        auto const v = value_at(t, time, is_rotation);
        auto& local = p.locals[t.joint];
        switch (t.path)
        {
        case channel_path::translation:
            local.translation = tg::vec3f(v[0], v[1], v[2]);
            break;
        case channel_path::rotation:
            local.rotation = as_quat(v).normalized();
            break;
        case channel_path::scale:
            local.scale = tg::vec3f(v[0], v[1], v[2]);
            break;
        }
    }
    return p;
}

sanim::pose sanim::blend(pose const& a, pose const& b, float weight)
{
    CC_ASSERT(a.locals.size() == b.locals.size(), "blended poses must be of one skeleton");
    auto const w = cc::clamp(weight, 0.f, 1.f);
    auto p = pose();
    p.locals.reserve(a.locals.size());
    for (auto i = isize(0); i < a.locals.size(); ++i)
    {
        auto const& x = a.locals[i];
        auto const& y = b.locals[i];
        p.locals.push_back({.translation = lerp3(x.translation, y.translation, w),
                            .rotation = nlerp(x.rotation, y.rotation, w),
                            .scale = lerp3(x.scale, y.scale, w)});
    }
    return p;
}

sanim::pose sanim::blend(pose const& a, pose const& b, cc::span<float const> weights)
{
    CC_ASSERT(a.locals.size() == b.locals.size(), "blended poses must be of one skeleton");
    CC_ASSERT(weights.size() == a.locals.size(), "a blend by joint takes one weight a joint");
    auto p = pose();
    p.locals.reserve(a.locals.size());
    for (auto i = isize(0); i < a.locals.size(); ++i)
    {
        auto const w = cc::clamp(weights[i], 0.f, 1.f);
        auto const& x = a.locals[i];
        auto const& y = b.locals[i];
        p.locals.push_back({.translation = lerp3(x.translation, y.translation, w),
                            .rotation = nlerp(x.rotation, y.rotation, w),
                            .scale = lerp3(x.scale, y.scale, w)});
    }
    return p;
}

cc::vector<float> sanim::subtree_weights(skeleton const& s, i32 root, float weight)
{
    CC_ASSERT(root >= 0 && root < s.size(), "the subtree's root must be a joint of the skeleton");
    auto weights = cc::vector<float>::create_filled(s.size(), 0.f);
    // parents come before their children, so one pass reaches every joint below the root
    auto inside = cc::vector<bool>::create_filled(s.size(), false);
    for (auto j = isize(0); j < s.size(); ++j)
    {
        auto const parent = s.joints[j].parent;
        inside[j] = j == root || (parent >= 0 && inside[parent]);
        if (inside[j])
            weights[j] = weight;
    }
    return weights;
}

cc::vector<tg::mat4f> sanim::model_matrices(skeleton const& s, pose const& p)
{
    CC_ASSERT(p.locals.size() == s.size(), "the pose must be of this skeleton");
    auto model = cc::vector<tg::mat4f>();
    model.reserve(s.size());
    for (auto i = isize(0); i < s.size(); ++i)
    {
        auto const& j = s.joints[i];
        auto const local = p.locals[i].to_mat();
        model.push_back(j.parent < 0 ? j.offset * local : model[j.parent] * (j.offset * local));
    }
    return model;
}

cc::vector<tg::mat4f> sanim::skinning_matrices(skeleton const& s, cc::span<tg::mat4f const> model)
{
    CC_ASSERT(model.size() == s.size(), "one model matrix a joint");
    auto out = cc::vector<tg::mat4f>();
    out.reserve(s.size());
    for (auto i = isize(0); i < s.size(); ++i)
        out.push_back(model[i] * s.joints[i].inverse_bind);
    return out;
}

sanim::clip const* sanim::find_clip(cc::span<clip const> clips, cc::string_view name)
{
    for (auto const& c : clips)
        if (c.name == name)
            return &c;
    return nullptr;
}

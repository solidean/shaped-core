#pragma once

#include <clean-core/container/span.hh>
#include <clean-core/container/vector.hh>
#include <clean-core/string/string.hh>
#include <clean-core/string/string_view.hh>
#include <shaped-animation/fwd.hh>
#include <typed-geometry/linalg/mat.hh>
#include <typed-geometry/linalg/quat.hh>
#include <typed-geometry/linalg/vec.hh>

// Skeletons, the clips that move them, and the poses a clip gives at a moment, all on the CPU.
// A pose is local transforms, one a joint; model_matrices turns it into where each joint is, and skinning_matrices into what a vertex is moved by.

/// A joint's local transform: scale, then rotation, then translation, as glTF composes them.
struct sanim::joint_transform
{
    tg::vec3f translation = tg::vec3f::zero;
    tg::quat_f rotation = tg::quat_f::identity;
    tg::vec3f scale = tg::vec3f(1, 1, 1);

    [[nodiscard]] tg::mat4f to_mat() const;
};

/// One bone of a skeleton.
struct sanim::joint
{
    cc::string name;
    /// The joint this one hangs from, earlier in the skeleton, or -1 for a root.
    i32 parent = -1;
    /// What sits between the joint and its parent, or the model for a root: the transforms of a file's nodes there that are not joints.
    tg::mat4f offset = tg::mat4f::identity;
    /// Its local transform when nothing animates it.
    sanim::joint_transform rest;
    /// From the mesh as bound into the joint's own space.
    tg::mat4f inverse_bind = tg::mat4f::identity;
};

/// Joints ordered so every parent comes before its children, which is what lets a pose be resolved in one pass.
struct sanim::skeleton
{
    cc::vector<sanim::joint> joints;

    [[nodiscard]] isize size() const { return joints.size(); }
    /// The joint called `name`, or -1.
    [[nodiscard]] i32 find(cc::string_view name) const;
};

/// Which part of a joint's local transform a track drives.
enum class sanim::channel_path : cc::u8
{
    translation,
    rotation,
    scale,
};

/// How a track gets from one keyframe to the next.
enum class sanim::interpolation : cc::u8
{
    /// translations and scales straight, rotations along the shorter arc
    linear,
    /// each keyframe held until the next
    step,
};

/// The keyframes of one part of one joint.
/// `values` holds one a keyframe, xyz for a translation or scale and the quaternion's xyzw for a rotation.
struct sanim::track
{
    i32 joint = 0;
    sanim::channel_path path = sanim::channel_path::rotation;
    sanim::interpolation interpolation = sanim::interpolation::linear;
    /// Seconds, ascending; there must be as many as values and at least one.
    cc::vector<float> times;
    cc::vector<tg::vec4f> values;
};

/// A named animation of one skeleton: tracks over [0, duration].
/// A joint no track drives stays at its rest transform.
struct sanim::clip
{
    cc::string name;
    float duration = 0.f;
    cc::vector<sanim::track> tracks;
};

/// Every joint's local transform at one moment, one a joint of the skeleton it was made for.
struct sanim::pose
{
    cc::vector<sanim::joint_transform> locals;
};

namespace sanim
{
/// Every joint at rest.
[[nodiscard]] pose rest_pose(skeleton const& s);

/// The pose `c` gives at `time` seconds: wrapped into the clip when `looping`, held at either end otherwise.
[[nodiscard]] pose sample(skeleton const& s, clip const& c, float time, bool looping = true);

/// `a` moved towards `b` by `weight` in [0, 1]: translations and scales straight, rotations along the shorter arc.
/// Both must be poses of one skeleton.
[[nodiscard]] pose blend(pose const& a, pose const& b, float weight);

/// `a` moved towards `b` joint by joint, each by its own weight in [0, 1], `weights[j]` for joint j: a layer over part of a body.
/// Both must be poses of one skeleton, and `weights` must hold one weight a joint.
[[nodiscard]] pose blend(pose const& a, pose const& b, cc::span<float const> weights);

/// One weight a joint of `s`: `weight` for `root` and every joint below it, zero for the rest,
/// as a layer over one limb, or over the body above the hips, blends.
/// `root` must be a joint of `s`.
[[nodiscard]] cc::vector<float> subtree_weights(skeleton const& s, i32 root, float weight = 1.f);

/// Where each joint is in the model, its parents' transforms composed onto its own.
[[nodiscard]] cc::vector<tg::mat4f> model_matrices(skeleton const& s, pose const& p);

/// What moves a vertex bound to each joint: its model matrix after its inverse bind matrix.
/// At rest these are the identity, up to rounding, for a skeleton bound in its rest pose.
[[nodiscard]] cc::vector<tg::mat4f> skinning_matrices(skeleton const& s, cc::span<tg::mat4f const> model);

/// The clip called `name` among `clips`, or nullptr.
[[nodiscard]] clip const* find_clip(cc::span<clip const> clips, cc::string_view name);
} // namespace sanim

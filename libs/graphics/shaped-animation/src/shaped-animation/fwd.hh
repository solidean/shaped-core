#pragma once

#include <clean-core/fwd.hh>
#include <clean-core/record/domain_fwd.hh>

// The API index: every shaped-animation type, declared once here and defined qualified in its own header.

namespace sanim
{
using namespace cc::primitive_defines;

struct joint_transform;        // a translation, rotation and scale, as a joint's local pose
struct joint;                  // one bone of a skeleton: its parent, rest pose and inverse bind matrix
struct skeleton;               // joints ordered parents first
enum class channel_path : u8;  // which part of a joint's pose a track drives
enum class interpolation : u8; // how a track interpolates between keyframes
struct track;                  // keyframes of one part of one joint
struct clip;                   // a named animation: tracks over a duration
struct pose;                   // every joint's local transform at one moment
struct skinned_vertex;         // a vertex bound to up to four joints
struct skinned_material;       // what a vertex's material says about its look
struct skinned_mesh;           // vertices bound to a skeleton, and their triangles
struct posed_vertex;           // a vertex where a pose puts it
struct gltf_import_options;    // what load_gltf leaves out
struct model;                  // a skeleton, its clips and the mesh it deforms

/// The domain every recording site in shaped-animation is attributed to.
CC_REC_DECLARE_DOMAIN(g_rec_domain);
} // namespace sanim

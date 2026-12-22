# shaped-animation cheat sheet

Skeletons, clips, poses and CPU skinning.
Namespace `sanim`; headers included by full path from `src/`.

**Recording domain:** `sanim`.

## Skeletons, clips and poses

```cpp
#include <shaped-animation/animation.hh>

sanim::joint_transform{.translation, .rotation, .scale};  // scale, then rotation, then translation; .to_mat()
sanim::joint{.name, .parent, .offset, .rest, .inverse_bind}; // parent -1 for a root; offset: non-joint nodes in between
sanim::skeleton s;  s.joints;  s.size();  s.find("head");    // joints PARENTS FIRST; find -> i32, -1 if absent
sanim::track{.joint, .path, .interpolation, .times, .values}; // path translation | rotation | scale; values xyz or quat xyzw
sanim::clip{.name, .duration, .tracks};                       // a joint no track drives stays at rest
sanim::find_clip(clips, "Idle");                              // clip const*, nullptr if absent

sanim::rest_pose(s);                                  // pose: every joint at rest
sanim::sample(s, clip, seconds, looping = true);      // pose: wrapped when looping, held at the ends otherwise
sanim::blend(a, b, weight);                           // pose: lerp t/s, shorter-arc nlerp r; same skeleton
sanim::blend(a, b, weights);                          // pose, each joint by weights[j]: a layer over part of a body
sanim::subtree_weights(s, s.find("spine"), w);        // vector<float>: w for that joint and all below it, 0 elsewhere
sanim::model_matrices(s, pose);                       // vector<mat4f>: each joint in the model
sanim::skinning_matrices(s, model);                   // vector<mat4f>: model * inverse_bind; identity at rest
```

## Skinning

```cpp
#include <shaped-animation/skinning.hh>

sanim::skinned_vertex{.position, .normal, .uv, .joints, .weights, .material}; // 4 u16 joints, weights summing to 1
sanim::skinned_mesh{.vertices, .indices, .materials};                       // triangles, 3 indices each
sanim::skinned_material{.name, .base_color, .base_color_image};             // image: ENCODED png/jpg bytes, or empty
sanim::skin(mesh, skinning);                          // vector<posed_vertex{position, normal}>, linear blend
```

## glTF

```cpp
#include <shaped-animation/gltf_import.hh>

sanim::load_gltf(doc, {.skip_nodes = names});         // result<model{skeleton, clips, mesh}> from the FIRST skin
```

- **A rigid mesh below a joint is bound to it wholly**, as it hangs at rest; `skip_nodes` leaves out a node and everything below it.
- **Only joints animate**: channels on other nodes, morph weights and cubic-spline tangents are left out.
- **Normals skin by the matrices' linear part**, right for rotations and uniform scales, which every common rig is.

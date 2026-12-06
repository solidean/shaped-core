# shaped-animation

Skeletal animation on the CPU: skeletons, the clips that move them, poses sampled and blended from clips, and linear blend skinning.
Namespace `sanim`.
Depends on clean-core, typed-geometry and babel-serializer, whose glTF reader `sanim::load_gltf` reads a skinned model through.

Everything is plain data: a skeleton is a vector of joints ordered parents first, a clip a vector of keyframe tracks, a pose a local transform a joint.
The steps from a clip to posed vertices are free functions, each one a value in and a value out:

```cpp
auto const model = sanim::load_gltf(babel::gltf::read(bytes).value()).value();
auto const& walk = *sanim::find_clip(model.clips, "Walking_A");
auto const pose = sanim::blend(sanim::sample(model.skeleton, idle, t), sanim::sample(model.skeleton, walk, t), 0.7f);
auto const posed = sanim::skin(model.mesh, sanim::skinning_matrices(model.skeleton, sanim::model_matrices(model.skeleton, pose)));
```

A blend by joint layers one clip over part of a body, as an upper body's gesture over the legs' walk: `sanim::blend(walking, waving, sanim::subtree_weights(s, s.find("spine")))`.
Skinning runs on the CPU, which suits a handful of characters; a renderer that skins on the GPU takes the skinning matrices instead.
[cheat-sheet.md](cheat-sheet.md) is the API at a glance.

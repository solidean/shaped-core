---
created: 2026-12-16
priority: someday
refs:
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/check/flatten_expr.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/ir/lower_query.cc
  - file: libs/graphics/shaped-graphics-language/src/shaped-graphics-language/emit/impl/text_writer.cc
  - file: libs/graphics/shaped-graphics-language/docs/reserved-bindings.md
---

# A trace of an element of a binding array of acceleration structures works on some targets only

`many: acceleration_structure[.triangles][2]` is accepted as a binding member, and whether `many[1]` can be traced depends on the target and on the kind of trace.
Nothing in production traces one, so this is recorded and left (2026-12-16).

Measured at `05dada029` with `sgl emit`, all of `ray_query`, `raytracing_pipeline` and `binding_arrays` granted:

| target | `trace(scenes.many[1], …)` in a raygen stage | `frame.many[1].trace(…)`, a ray query |
|---|---|---|
| `hlsl-dx12`, `dxil` | compiles | `unsupported-yet` |
| `msl` | compiles, and Apple's compiler takes it | `unsupported-yet` |
| `spirv` | `unsupported`, naming the array | `unsupported-yet` |
| `hlsl-vulkan` | **writes wrong text without an error** | `unsupported-yet` |
| `wgsl` | `target-lacks-feature`, `binding_arrays` | `unsupported-yet` |

The same programs with one structure in place of the array compile to `hlsl-dx12`, `hlsl-vulkan` and `msl`.

## The three causes

- **Ray queries.** The prelude's `trace` hands `by_target` a native and an emulated form, and flatten builds both on every target.
  The emulated one calls `acceleration_root(world)`, whose position flatten finds only for a whole binding member (CHK-325), so an element fails.
  The message names the prelude's line, "a construct the flat tree cannot hold yet", and not the array.
- **SGL's own SPIR-V.** `lowering::acceleration_structure` traces by address and refuses an element, the native gap [reserved-bindings.md](../reserved-bindings.md) states.
- **HLSL for vulkan.** The writer puts the address in place of the whole array and then indexes it:
  `TraceRay(sg_acceleration_from_address(sg_acceleration_addresses[0].xy)[1], …)`.
  A structure cannot be indexed, so DXC should refuse it, which was not run.
  [reserved-bindings.md](../reserved-bindings.md) says an element names its descriptor there.

## Two ways out

Either way the answer should be the same on every target that has the features.

- **Support it:** an element has no emulated form, refused by name where a software trace is asked for, and both vulkan routes trace it by its descriptor.
  A partitioned tlas has no descriptor, so it could not be such an element on vulkan.
- **Refuse it in check**, with one error naming the array.
  That takes away the raygen traces that compile on dx12 and metal today, which Quest3D's tests use.

## Repro

```sgl
require ray_query
require binding_arrays

binding frame:
    many: acceleration_structure[.triangles][2]
    output: mut buffer[float]

@compute(1) fun query(@thread_id id: int3){frame}:
    let r = ray(origin = pos3(0.0, 0.0, 0.0), direction = vec3(0.0, 0.0, 1.0))
    let h = frame.many[1].trace(r, flags = ray_flags.force_opaque)
    frame.output[id.x] = h.t
```

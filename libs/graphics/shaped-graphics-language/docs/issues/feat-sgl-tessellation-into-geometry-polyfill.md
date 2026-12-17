---
created: 2026-12-17
parent: epic-sgl-every-stage-everywhere
refs:
  - file: libs/graphics/shaped-graphics-language/docs/spec/incubator/stage-polyfills.md
  - file: libs/graphics/shaped-graphics/src/shaped-graphics/context/uncached.cc
  - issue: feat-sgl-geometry-stage-polyfill
  - issue: feat-sgl-tessellation-polyfill
  - issue: bug-sg-tessellation-polyfill-scratch-worst-case-per-patch
---

# A pipeline with tessellation and a geometry stage has no polyfill, on metal and webgpu

Each of the two polyfills draws alone, and a pipeline of vertex, control, evaluation and geometry stages is refused.
So such a pipeline draws on dx12 and vulkan, and on no target without the native stages.

## Why they do not combine

- **The geometry polyfill takes its corners from the vertex stage.**
  Both its forms, compute and mesh, assemble a primitive from the draw's index and vertex buffers and run the vertex stage on each corner (CHK-525).
  Behind tessellation, a corner is the evaluation stage's output at a domain point.
- **The tessellation polyfill ends in a draw into the rasterizer.**
  Its evaluation pass writes each point's output, and an indexed indirect draw reads them back through a vertex half (CHK-527).
  No geometry stage has a place between the two.
- **sg refuses the pair**, in `uncached.cc`.
  `tessellation_refusal_of` refuses a polyfilled tessellation beside a geometry or a mesh stage, and `geometry_mesh_refusal_of` a geometry mesh route beside a tessellation polyfill.

Read from the code and the spec at `d2d9515e4`; no chained pipeline was run.

## Who needs it

Quest3D's fur, 3D grass, foliage and ivy passes are all such chains, and its Metal backend leaves them out.
They take triangle patches of 3 control points with `.integer` partitioning, and their geometry stages append up to 4 or 8 vertices.
Quest3D compiles with SGL and does not draw through sg, so it needs the SGL half and the reserved bindings, not sg's drawing.
It may rewrite those passes without the stages instead, so this is no blocker for it today.

## A possible shape

A geometry form whose corners are read rather than computed:

- Tessellation's passes run as they do today, up to the evaluated points and the indices.
- The geometry stage then assembles primitive `p` from the tessellator's indices, reads each corner from the evaluated points, and runs its body.
- **As a mesh stage on metal**, over the primitive count the scan found, so its draw is a GPU-written one.
- **As a compute pass on webgpu**, into the primitive's fixed slots as today.

## To settle

- The geometry stage's input words are the evaluation stage's output words, where CHK-525 takes the vertex stage's.
- `primitive_id` in a geometry stage behind tessellation, checked against dx12 and vulkan.
- The order: patch order, then the tessellator's within a patch, then as appended.
- WebGPU's storage buffers: the control pass alone is already over the default of eight a stage.
- The scratch: the geometry stage's slots multiply what each patch reserves at its largest factor, which is gigabytes already.
  That part is bug-sg-tessellation-polyfill-scratch-worst-case-per-patch.

## Done when

- One pipeline of all four stages draws the same image on metal and webgpu as on dx12, with factors that differ per patch.
- sg accepts the pair where it has both polyfills, and what stays unsupported is refused by name.

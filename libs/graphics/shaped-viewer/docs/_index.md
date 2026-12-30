# shaped-viewer docs

Documentation hub for shaped-viewer.
For the library overview start at the [readme](../readme.md).
For the whole graphics family see [docs/graphics.md](../../../../docs/graphics.md); for repo-wide docs see [docs/_index.md](../../../../docs/_index.md).

shaped-viewer is built on [shaped-rendering](../../shaped-rendering/readme.md), and has a **first vertical slice** rather than a finished renderer.

## Topics

- [structure](structure.md) — the module roadmap, with a status tag per entry.
- [asset-loading](asset-loading.md) — the mesh / asset importer: the CPU / GPU type split, the resource recipe model, and the glTF to OpenPBR mapping.
- [lights](lights.md) — one light record tagged by the integrator's path: placement, units, shaping, identity, and the landing order for the GPU side.
- [canvas](canvas.md) — drawings: 2D vector content built once like a mesh, instanced on a canvas in 2D and on a scene in 3D.
- [quadrics](quadrics.md) — analytic quadric primitives as a second scene-item kind: the record, the procedural BLAS batching, and the material fork.
- [paper-figures](paper-figures.md) — a guide with complete code: 3D figures for print, as an object layer and a shadow layer, composited and labeled in Python.
- [raster](raster.md) — the raster path: the same materials drawn rather than traced, lit directly, and the G-buffer seam the hybrid mode grows from.
- [wavefront](wavefront.md) — the wavefront path tracer: its stages, the decisions behind them, and what was rejected.
  Built, and the default; the megakernel stays as the other integrator.
- [plans/rendering-roadmap](plans/rendering-roadmap.md) — what is open after the wavefront tracer, across sv, sr, sg and SGL, and in what order.
  A plan being built: G0 to G2, D0 and D1 have landed.
- [plans/raster-bound](plans/raster-bound.md) — the bound raster mode: sv on WebGPU and phones, without bindless and without ray-tracing pipelines.
  A plan, nothing built; its checkpoints are [epic-sv-raster-bound](issues/epic-sv-raster-bound.md)'s children.
- [coding-guidelines](coding-guidelines.md) — sv-specific conventions (thin for now) on top of the repo-wide ones.
- [issues](issues/) — what is broken, planned or open, one file each; `uv run dev.py issues list --in libs/graphics/shaped-viewer` lists them.

## Conventions

- Namespace `sv`; depends on shaped-rendering (and transitively shaped-graphics, typed-geometry, clean-core).
- Code follows the repo [coding-guidelines](../../../../docs/coding-guidelines.md) plus the sv-specific [coding-guidelines](coding-guidelines.md).
  `.clang-format` is authoritative for formatting.

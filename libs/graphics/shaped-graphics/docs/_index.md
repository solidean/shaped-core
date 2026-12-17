# shaped-graphics docs

Documentation hub for shaped-graphics.
For the library overview, types, and how to include headers, start at the [readme](../readme.md).
For the whole graphics family see [docs/graphics.md](../../../../docs/graphics.md);
for repo-wide docs see [docs/_index.md](../../../../docs/_index.md).

## Source organization

Headers live in `src/shaped-graphics/`, one folder per topic.
Only the cross-cutting vocabulary sits at the root — `fwd.hh`, `all.hh`, `types.hh`, `exceptions.hh`, `bytes_future.hh`.
The [readme](../readme.md#file-organization) has the per-folder table, the include-path rule and the umbrella-header convention.

## Topics

- [shaders](shaders.md) — how a shader gets from a file you edit to something a context can build a pipeline from: declaring a package, `acquire(ctx)`, hot reload, and dev-vs-shipping.
  Most of that machinery lives *downstream* of sg (shaped-shader-library, shaped-shader-compiler-dxc) — sg owns only `compiled_shader` and what a context accepts — but this is where to start looking.
- [render-routines](render-routines.md) — the render-routine framework.
  `sg::render_routine<Derived, Params>` has two coroutine init phases and is hot-reload-aware, reached by type via `try_acquire(cmd)` / `prewarm(ctx)` / `evict(ctx)`.
  `ctx.routines.tick()` is what initializes; nothing else does.
  The per-context `ctx.routines` registry self-registers lazily and has `clear()`; `sg::reload_generation` is the counter that invalidates.
  Concrete routines live in shaped-rendering.
- [structure](structure.md) — the module roadmap with `[done]`/`[in progress]`/`[planned]` status.
  This is the living design document; update it as the API lands.
- [coding-guidelines](coding-guidelines.md) — the sg-specific conventions on top of the repo-wide ones.
  Handles, mutable-vs-immutable types, abstract interfaces backends derive from directly, smurf naming, and the duplication-over-abstraction stance.
  Extend it whenever generic advice turns out not to fit sg.
- [writing a backend](writing-a-backend.md) — the procedure for building one: what to do before any rendering code, the milestone order, which sg abstractions turned out portable and which forked.
  Written from the vulkan build-out and grown as it goes, because only a second implementation knows which of the first one's choices were the API leaking through.
- [testing](testing.md) — the two test tiers: backend-agnostic API tests (`INVOCABLE_TEST`, run against every backend) vs per-backend smoke + internal-invariant suites, and where a new test goes.
- [tier1-pipeline-tests](tier1-pipeline-tests.md) — the plan for executing the pipeline semantics in tier 1: the harness, the enum zoo, and the sg follow-ups it found.
- [issues](issues/) — open issues: known bugs, gaps and follow-ups, one file each.

## Concepts

Deep-dives on cross-cutting sg mechanisms — the design decisions a topic rests on.
A concept doc answers "what is this and why is it shaped this way?".
It is not the full API — that is the [cheat-sheet](../cheat-sheet.md) — and not the roadmap, which is [structure](structure.md).
Where a concept doc has a per-backend section, it sits at the end, so the body stays backend-neutral.

- [context](concepts/context.md) — `sg::context` itself: why there is no `sg::create_context`, the six creation scopes and how to pick between them,
  the frame loop, shutdown, and how device loss surfaces.
- [backends](concepts/backends.md) — what a backend is, why we duplicate rather than abstract across them, and how each backend carries its own tests (feature smoke + backend-internal invariants).
- [epochs](concepts/epochs.md) — frame-level GPU resource lifetime + CPU↔GPU synchronization: the epoch counter/fence, advance/retire, deferred deletion, and finalizers.
- [metrics](concepts/metrics.md) — `ctx.metrics`: the stats every backend counts, when a reading includes what, and which stats a backend cannot see.
- [gpu-metrics](concepts/gpu-metrics.md) — GPU memory and load: why they live in sg rather than cc, and why the board size and the process budget are not the same scale.
- [gpu-capture](concepts/gpu-capture.md) — one epoch captured in RenderDoc or PIX by `SC_SG_CAPTURE`, with no change to the program, and how a script reads the capture back.
- [threading](concepts/threading.md) — the per-backend `thread_model`: which context operations are concurrency-safe and which must be externally synchronized.
- [command recording](concepts/command-recording.md) — `sg::command_list`: single-use, submit-or-drop-once, bound to its epoch,
  and the seven recording scopes (`cmd.upload` … `cmd.query`) every GPU operation is reached through.
- [barriers](concepts/barriers.md) — access tracking + GPU barriers: access inferred from each op, the three-timeline minimal-barrier state machine, and the concurrent-command-list slot model.
- [views](concepts/views.md) — strongly-typed resource views: typed by element type `T`, the access×layout axes shared across shading languages, and the erased `raw_view` backends consume.
- [textures](concepts/textures.md) — the `raw_texture` resource vs the typed `texture<Traits>` wrapper, the derived-not-flagged `texture_description` shape, and the restrictive `pixel_format` set.
- [anisotropic LOD](concepts/anisotropic-lod.md) — why one `sg::sampler` picks the same mip level on dx12 and vulkan, the NVIDIA blend that needed correcting, and how lod-probe measures it.
- [bindings](concepts/bindings.md) — `compiled_shader` reflection: the backend-agnostic `binding` vocabulary (`binding_type`, `(set, index)`) and how a binding validates a bound `raw_view`.
- [caches](concepts/caches.md) — the content-addressed get-or-create caches for binding layouts, compute and raytracing pipelines (async), and compiled shaders:
  `ctx.uncached` (raw) vs `ctx.cached`, the keys, and the provider tiers.
- [acceleration structures](concepts/acceleration-structures.md) — ray-tracing `blas`/`tlas`:
  opaque driver-built structures whose creation is a recorded `cmd.raytracing` build, the DXR∩Vulkan input vocabulary, and the persistent-vs-transient handle lifetime.
- [raytracing pipeline](concepts/raytracing-pipeline.md) — the full DXR path:
  a `raytracing_pipeline` (state object) + `raytracing_shader_table` + `cmd.raytracing.dispatch_rays`, the two-phase handle/index model, and why records hold only a shader identifier.
  Also which backend has `ray_query` and `raytracing_pipeline`, and what metal and webgpu make of them.
- [raster pipeline](concepts/raster-pipeline.md) — the graphics path:
  a `raster_pipeline` (PSO) with its fixed-function state baked in, why the target formats live in the description,
  and how draws record on the `rendering_scope` handle as well as `cmd.raster` / `cmd.raster.manual`.
- [indirect draws](concepts/indirect-draws.md) — draws the GPU parameterizes and counts, what each becomes per backend, and how metal lowers the count and at what cost.
- [presentation](concepts/presentation.md) — the swapchain: why the acquired view rather than the swapchain is this frame's size,
  back buffers as ordinary borrowed textures, the present handshake split around the submit, and the present fence beside the epoch fence.
- [inline upload](concepts/upload.inline.md) — latency-critical CPU→GPU buffer writes through an epoch-reclaimed UPLOAD ring buffer, usable later in the same command list.
- [async upload](concepts/upload.async.md) — bulk CPU→GPU streaming on a dedicated copy queue (`ctx.upload`), off the frame path, with automatic per-resource sync so later lists auto-wait.
- [inline download](concepts/download.inline.md) — asynchronous GPU→CPU readback through a READBACK ring buffer drained by an actor, with epoch-granular space reclaim and drop-to-cancel futures.
- [async download](concepts/download.async.md) — bulk GPU→CPU readback on a dedicated copy queue (`ctx.download`), off the frame path, with automatic per-resource sync in both directions.
- [streaming](concepts/streaming.md) — the weaker transfer tier (`ctx.stream`): no automatic sync, and a handle instead — priority, progress, cancellation and a `cc::async` completion.
- [GPU queries](concepts/queries.md) — `cmd.query.record_gpu_timestamp`: pooled query heaps leased per list, one batched readback per heap at submit, and the poll-after-submit `gpu_timestamp` result.

## Plans

Designs, each stating its status at the top.

- [sticky array declarations](plans/sticky-array-declarations.md) — an array declaration that lives until the caller withdraws it.
  A bindless table bound for many ops is then tracked once rather than per op.
- [clusters and partitioned TLAS](plans/clusters-and-partitioned-tlas.md) — proposed: D3D12's and Vulkan's clustered geometry and partitioned TLAS, built indirectly.
  Ownership moves from what an instance names to what a structure may name.

## Conventions

- Namespace `sg`; depends on clean-core (vocabulary types + assertions) and typed-geometry (math types).
- Code follows the repo [coding-guidelines](../../../../docs/coding-guidelines.md) plus the sg-specific [coding-guidelines](coding-guidelines.md).
  `.clang-format` is authoritative for formatting.

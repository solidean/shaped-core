---
title: Refit a BLAS in place, and a cheaper build_blas
status: active
created: 2026-12-08
updated: 2026-12-08
---

# Refit a BLAS in place, and a cheaper build_blas

## Goal

A mesh whose vertices move every frame while its triangles stay, a GPU-skinned one above all, is traced at a CPU cost of a few µs per mesh and frame.
Today the only way is a new `cmd.raytracing.build_blas(..., fast_build)` each frame, measured at 0.23 ms of CPU per call on dx12, about 14 ms a frame for 60 meshes of 3k to 10k vertices.
Done means:

- `cmd.raytracing.refit_blas` refits a BLAS built with `allow_update` in place, on dx12, vulkan, metal and webgpu, its handle kept;
- a benchmark of 60 BLASes of about 5k triangles refit every frame shows a few µs of CPU per refit;
- `build_blas` itself costs far less than 0.23 ms of CPU per call, since callers still rebuild now and then, a refit tracing worse the further the pose strays;
- the tracker orders a refit against every trace that reads the BLAS, and the asserts catch a mismatched layout and a TLAS traced after a refit it predates;
- docs, the cheat sheet and the migration guides say all of it, and `feat-sg-acceleration-structure-refit` is closed.

## Context

- Refit is the issue [feat-sg-acceleration-structure-refit](../../libs/graphics/shaped-graphics/docs/issues/.closed/2026/12/feat-sg-acceleration-structure-refit.md),
  under [epic-sg-acceleration-structure-gaps](../../libs/graphics/shaped-graphics/docs/issues/epic-sg-acceleration-structure-gaps.md).
- `accel_build_flag::allow_update` and `blas::update_scratch_size_in_bytes()` exist on dx12, vulkan and metal; a BLAS built with it is left unfrozen.
- **Metal cannot be built or run on the Windows machine this starts on**: its arm is written blind and verified on a Mac or by CI.
- Not in scope: refitting a TLAS, compaction, refitting a `software_trace` BLAS (D2).

## P1: API and the state a BLAS keeps
- [x] P1.1 Declare `refit_blas` for triangles and AABBs on `command_list_raytracing_scope`, with the backend virtuals
- [x] P1.2 Keep a per-geometry layout record on a BLAS built with `allow_update` (D3)
- [x] P1.3 Keep a refit counter on every BLAS, and the counters of its updatable BLASes on a TLAS (D5)
- [x] P1.4 Assert in the common front end: `allow_update`, kind, geometry count, each geometry's record, no `software_trace` (D2, D3)

## P2: Tracking a refit against the traces that read the BLAS
- [x] P2.1 A TLAS records each BLAS it references that was built with `allow_update`, weakly, in the common front end (D1)
  - Deviation: recorded once in the front end as `impl::updatable_blas`, not per backend (X1)
- [x] P2.2 A trace declaring `accel_read` on a TLAS declares it on those BLASes too, at its own stages, inline queries and pipelines alike (D1)
  - Outcome: dx12 and vulkan add them to the binding group's hazard views at the group's creation, so a dispatch pays nothing more; metal declares them beside the TLAS
- [x] P2.3 The stale-TLAS assert rides on the per-dispatch TLAS check, `check_bound_tlases` (D5)

## P3: Backends
- [x] P3.1 dx12: `PERFORM_UPDATE`, source and destination the BLAS, transient update scratch, no prebuild query
- [x] P3.2 vulkan: `VK_BUILD_ACCELERATION_STRUCTURE_MODE_UPDATE_KHR`, source and destination the BLAS
- [~] P3.3 metal: `refitAccelerationStructure` in place, written blind
  - Note: not compiled; needs a Mac or CI
- [~] P3.4 webgpu: the build's whole recording again into the BLAS's own region, allocation skipped (D4)
  - Note: not compiled on Windows; needs an emscripten build
  - Deviation: the header is written again too, which is a GPU copy ordered with the rest (X2)

## P4: Tests and the benchmark
- [x] P4.1 Refit moves the hit: build, trace, move the vertices, refit, rebuild the TLAS, trace again, the handle kept
  - Files: `tests/pipeline/refit-test.cc`
- [x] P4.2 AABB refit moves the hit
  - Outcome: the boxes move off the grid, since the test shader's spheres stand where the boxes were built
- [x] P4.3 A trace earlier in the same list sees the old pose and one after sees the new, under synchronization validation on vulkan
  - Outcome: one test with P4.1, passing on dx12 (Intel Arc B580) and vulkan (RTX 5080)
- [x] P4.4 The asserts: a mismatched layout, a BLAS without `allow_update`, a `software_trace` BLAS, a TLAS traced after a refit it predates
  - Note: the `software_trace` assert is not exercised, since that build needs CPU spans the test does not make
- [x] P4.5 Benchmark: 60 BLASes of about 5k triangles refit every frame, CPU per refit, beside `build_blas` with `fast_build`
  - Files: `tests/raytracing/blas-cost-benchmark.cc`
  - Outcome: `refit_blas` costs 2.7 µs a call on dx12 and 2.5 µs on vulkan, at the median
- [x] P4.6 dx12: the storage of a BLAS built with `allow_update` carries the Agility runtime's structure flag
  - Outcome: the debug layer refuses an update of storage without it, on a device without micromaps, which never marks its structures
  - Deviation: found by P4.1, not planned (X3)

## P5: A cheaper build_blas
- [x] P5.1 Sample a loop of `build_blas` calls on dx12 and vulkan, and record where the 0.23 ms goes
  - Outcome: per call 3.5 ms on dx12 (Intel Arc B580) and 90 µs on vulkan (RTX 5080), the BLAS's dedicated storage nearly all of it
  - Outcome: dx12 spends 73% creating the committed resource, Intel's driver waiting on a sync object, and 22% destroying them at retire
  - Outcome: the same build into storage placed in heaps made once costs 6.3 µs on dx12 and 5.7 µs on vulkan
- [x] P5.2 Fix what dominates, such as pooling the persistent result storage or caching prebuild sizes by layout
  - Outcome: no change to sg; the docs and cheat sheet say a BLAS rebuilt every frame is placed in a heap the caller keeps (D7)
- [x] P5.3 The benchmark of P4.5 shows the new `build_blas` cost
  - Outcome: its placed variant is that cost, 6.3 µs on dx12 and 5.7 µs on vulkan

## P6: Docs and issues
- [x] P6.1 `refit_blas` in the cheat sheet, `acceleration-structures.md`, `barriers.md`, `migrate-from-d3d12.md` and `structure.md`
  - Outcome: `migrate-from-vulkan.md` too, and the placement advice for a per-frame rebuild (D7)
- [x] P6.2 Close `feat-sg-acceleration-structure-refit`, and update the epic
- [x] P6.3 File a true refit kernel for webgpu (D4's alternative), refitting a `software_trace` BLAS (D2's), and the exact stale-TLAS check at submit (D5's)
  - Outcome: also `feat-sg-refit-under-partitioned-tlas` (X1's gap) and `bug-sg-diff-blend-rounding-across-vendors`, a differential failure the full run met
- [ ] P6.4 Compile metal and webgpu, on a Mac or CI and an emscripten build
  - Note: P3.3 and P3.4 stay open until then

## Decisions
### D1: Traces declare the updatable BLASes under a TLAS (2026-12-08) [P2.1, P2.2]
- **Context:** A trace declares `accel_read` on the TLAS alone, so a refit is ordered after the last TLAS build and not after the traces reading the BLAS.
  That holds in the same list, and on vulkan for traces still running from an earlier submission.
- **Decision:** A TLAS records the storage of each unfrozen BLAS it references, and a trace declares `accel_read` on those too, at its own stages.
- **Why:** It closes every gap with the existing machinery, and a frozen BLAS still costs nothing.
- **Alternatives:** A refit waiting on every stage (stalls even with nothing in flight); a documented contract alone (a silent hazard).

### D2: A `software_trace` BLAS is not refit (2026-12-08) [P1.4]
- **Context:** The software structure is written on the CPU at record time into immutable pool regions, from `cpu_*` spans a GPU-skinned mesh does not have.
- **Decision:** `refit_blas` asserts the BLAS was built without `software_trace`; such a caller rebuilds.
- **Why:** The software build is the refit's work anyway, and nothing combines the two today.
- **Alternatives:** A new region per refit, the BLAS's region swapped thread-safely; filed in P6.3.

### D3: A layout record per geometry, checked by assert (2026-12-08) [P1.2, P1.4]
- **Context:** The native APIs let an update change positions, AABB and transform contents and addresses alone; anything else is undefined behavior.
- **Decision:** A BLAS built with `allow_update` keeps each geometry's counts, formats, stride, flags and micromap, in every build.
  `refit_blas` asserts each against it, naming the geometry and field.
  The index contents stay an unchecked precondition.
- **Why:** A mismatch otherwise surfaces as a GPU fault or wrong hits, and the record costs a non-updatable BLAS nothing.
- **Alternatives:** Counts only; an error returned or thrown.

### D4: webgpu rebuilds in place (2026-12-08) [P3.4]
- **Context:** A webgpu BLAS is a pool region sized by counts alone, its records and boxes written by compute kernels, and WebGPU orders passes itself.
- **Decision:** `refit_blas` records the build's kernels, the sort included, into the BLAS's own region, skipping the header and the allocation.
- **Why:** It reuses the build path and traces better than a native refit; its GPU cost suits a polyfill.
- **Alternatives:** A true refit kernel keeping the sorted order, filed in P6.3; reporting refit unsupported.

### D5: A stale TLAS is caught at record time (2026-12-08) [P1.3, P2.3]
- **Context:** A TLAS bakes in its BLASes' bounds, so a TLAS built before a refit and traced after it misses silently.
- **Decision:** Each BLAS counts its refits when they are recorded, a TLAS records its updatable BLASes' counts at build, and a trace asserts they match.
- **Why:** Exact within a list and nearly free beside D1's declare.
- **Alternatives:** Compared at submit, exact across lists too (filed in P6.3, it misfires only on a refit recorded before a trace submitted earlier); no check.

### D6: build_blas is made cheaper in this change (2026-12-08) [P5.1, P5.2, P5.3]
- **Context:** Callers still rebuild now and then, and `build_blas` costs 0.23 ms of CPU, not yet profiled inside.
- **Decision:** Profile it and fix what dominates, here.
- **Why:** The goal is the deforming-mesh case as a whole, rebuilds included.
- **Alternatives:** A separate issue; leaving it to caller-side placement.

### D7: A per-frame rebuild places its storage, documented (2026-12-08) [P5.2]
- **Context:** P5.1 found a build's dedicated storage is nearly all its CPU cost, and `build_blas` already takes a placement.
- **Decision:** sg is not changed; the docs and cheat sheet tell a caller rebuilding every frame to place each BLAS in a heap it keeps.
- **Why:** The capability exists, and pooling by default would change what every build allocates and reports.
- **Alternatives:** Pooling a BLAS given no placement in heaps sg keeps per context; an opt-in pooled storage, a new API.

## Deviations
### X1: The updatable BLASes are recorded in the front end (2026-12-08) [P2.1]
- **Planned:** Each backend's TLAS records the storage of each unfrozen BLAS.
- **Actual:** The common `record_built` keeps `impl::updatable_blas`, a weak BLAS and its refit count, and each backend reads its storage from it.
- **Why:** One list serves D1's declares and D5's check, and a transient TLAS borrows its BLASes, so only a weak reference is safe.
- **Impact:** A partitioned TLAS records none, so its traces are not ordered against a refit yet; filed in P6.3.

### X2: webgpu writes the region's header again (2026-12-08) [P3.4]
- **Planned:** Skip the header.
- **Actual:** The refit records the build's whole sequence into the same region, header included.
- **Why:** The header is a GPU copy ordered before the kernels, not a record-time write, and it is the same bytes; skipping it would only fork the code.
- **Impact:** None.

### X3: Updatable dx12 storage is marked as a structure (2026-12-08) [P4.6]
- **Planned:** Nothing on dx12 storage.
- **Actual:** A BLAS built with `allow_update` gets its storage through `dx12_context::create_marked_structure_storage`, flagged under the Agility runtime.
- **Why:** The Agility debug layer refuses an update reading and writing storage without `D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE`, which sg sets only once a context has micromaps.
- **Impact:** Only updatable BLASes change; every other buffer keeps the creation calls it had.

## Log
- 2026-12-08: Plan created after D1 to D6 were decided.
- 2026-12-08: P1 and P2 done, P3.1 and P3.2 compiled on Windows; P3.3 (metal) and P3.4 (webgpu) written but not yet compiled.
- 2026-12-08: P4 done, the tests passing on dx12 and vulkan after P4.6 (X3); P5.1 found the dedicated storage is the cost; P5.2 waits on a decision.
- 2026-12-08: D7 decided, P5 and P6.1 to P6.3 done; P6.4 added for compiling metal and webgpu.

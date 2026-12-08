# CLAUDE.md

**This file is for quick orientation, not for knowledge.**
It says what exists, where to look, and the few rules that bind every change.
Knowledge lives in docs and comments, where a human finds it too, and an entry here points at it rather than restating it.
Skills follow the same rule: minimal agent-relevant steps, and a link to the doc that holds the rest.
A library's entry below is a few lines, written for whoever *uses* the library; what its developers need belongs in its own `docs/`.

## What this repo is

**shaped-core** is a collection of foundational C++ libraries by Shaped Code, powering SOLIDEAN, internal tools, customer projects, and research.

* C++23, CMake (>= 3.28), presets per platform/compiler (MSVC / Clang / GCC across Windows / Linux / macOS / Android).
* [dev.py](dev.py) is the unified build & test driver, run via `uv` (Python 3.14+) — see the `building-and-testing` skill.
* The library set is **growing** — the list below is current, not exhaustive.

---

## Project layout

Libraries live under `libs/<category>/<lib>`: `src/<lib>/` (colocated `.hh`/`.cc`), `tests/` (a `<lib>-test` binary), an optional `examples/` (`<lib>-<name>-example` binaries) and an optional `docs/`.
Cross-library examples — the ones belonging to no single library — live in `examples/<category>/<example>/` at the repo root.

One-liner per library:

* **`libs/base/clean-core`** — foundational data structures, memory utilities, assertions, and low-level primitives (`span`, `vector`, `string`, `optional`, `result`, fixed containers,
  `function_ref`, …). Namespace `cc`.
  No dependencies.
  Also home to **`cc::rec`** (`record/`), the one event stream logging, profiling, values, stats and tracing all write into —
  a recording is a value type, which is what makes live observability, crash forensics and test assertions one mechanism.
  [docs/logging.md](libs/base/clean-core/docs/logging.md) and [docs/profiling.md](libs/base/clean-core/docs/profiling.md) are the user-facing halves;
  [docs/systems/recording.md](libs/base/clean-core/docs/systems/recording.md) is the mechanism.
  **Every library has a recording domain and logs its diagnostics** — a library never prints, and never writes its own `[lib]` prefix.
  Also home to the **system queries** (`platform/system_info.hh` and its neighbours) — what machine this is, how loaded it is, and what this process is consuming.
  Three concepts kept apart: a description cannot change, a snapshot is true now, a sampler is a rate.
  `cc::get_cpu_features()` is the allocation-free description runtime dispatch asks: AVX2, AVX-512, the x86-64 levels.
  [docs/systems/system-info.md](libs/base/clean-core/docs/systems/system-info.md) is the map; GPU load and VRAM live in `sg`, since no OS reports them.
* **`libs/base/nexus`** — lightweight C++23 test framework, Catch2 v3 CLI–compatible (discovery, filtering, sections, JUnit XML) for out-of-the-box IDE integration.
  Carries invocable (parametrized) tests, an API-sequence fuzzer, PGO benchmarks and hardware counters too — its [readme](libs/base/nexus/readme.md) has the map.
  **A passing test logs no warning or error it did not declare** — [docs/log-rule.md](libs/base/nexus/docs/log-rule.md).
  Namespace `nx`.
  Depends on clean-core, plus babel-data privately (`babel::json` writes its listing and perf sidecars).
  **nexus is a leaf**: nothing in shaped-core links it except test binaries, so it sits ON TOP of the libraries it tests despite living in `base/`, and it is added LAST in the root `CMakeLists.txt`.
  It takes `babel-data` rather than all of babel for a reason of its own: every `*-test` binary links nexus, so a nexus dependency is a repo-wide tax and only externals-free libraries belong there.
* **`libs/base/typed-geometry`** — strongly-typed C++23 math & geometry.
  The `scalar_traits` seam, `vec`/`pos`/`comp`/`bivec`/`mat`/`quat`/`dual_quat` and the first `geometry/` primitives exist.
  So does `tg::fixed_int<Bits>` (`fi128`, `fi192`, …): wrapping two's-complement integers for exact predicates, with `tg::mul<fi192>(a, b)`-style arithmetic across widths.
  Up to 256 bits that arithmetic is loop-free, from a committed generator.
  So is `tg::f16` (`half_float`): IEEE binary16 with explicit conversions, and arithmetic correctly rounded once per operation.
  Geometric queries are **members** (`a.intersects(b)`, `p.distance_to(seg)`), and an object type is **maximal** — `aabb3` is the solid box, its surface is `aabb3_surface`.
  [docs/plans/geometry-query-matrix.md](libs/base/typed-geometry/docs/plans/geometry-query-matrix.md) is that layer; curves, symbolic and mesh are planned.
  `camera/` is projections and views: `tg::perspective` is left-handed reverse-Z, and every other convention has an explicit name.
  `tg::view_projection`'s `project` / `unproject` pair is specified by its round trip — [docs/modules/camera.md](libs/base/typed-geometry/docs/modules/camera.md).
  Namespace `tg`.
  Depends on clean-core.
  Early stage — see its [docs/structure.md](libs/base/typed-geometry/docs/structure.md) roadmap.
* **`libs/base/clean-net`** — networking: TCP and datagrams, name resolution, TLS, HTTP and WebSocket clients, and a loopback dev server.
  Namespace `cnet`.
  Depends on clean-core.
  **The transport and the protocol clients are peers, not layers.**
  A browser has no sockets and does have `fetch`, and wasm is tier 1 — so HTTP is an interface with backends, and our transport is one of them.
  `cnet::http_level` is the capability ladder a caller checks once; the transport answers `is_supported()` instead.
  Nothing here requires blocking to obtain a result, and the reactor is driven through `cc::thread_pump_all()` like every other unthreaded system in the repo.
  Early stage — see its [docs/structure.md](libs/base/clean-net/docs/structure.md) roadmap and support matrix.
* **`libs/base/clean-simd`** — SIMD lane types: `cimd::f32x8<K>`, templated on the kernel `K` (`scalar`, `sse2`, `sse42`, `avx2`, `avx512`, `neon`, `simd128`).
  **Production code stays templated on `K`**, so one binary can dispatch between kernels; `cimd::local` is the explicit spelling for code that runs where it was built.
  One layout on every kernel (`cimd::storage<T, N>` is what a data structure holds), and opaque masks so AVX-512 keeps them in k-registers.
  An operator exists only where AVX2, NEON and SIMD128 each need ≤ 3 instructions; every one has a named member twin.
  The types are committed codegen from `tools/gen-simd.py`.
  Namespace `cimd`.
  Depends on clean-core.
  [docs/design.md](libs/base/clean-simd/docs/design.md) has the decisions; early stage.
* **`libs/data/babel-data`** — the externals-free base of babel: a base64 codec, a JSON reader and writer, and a block-level markdown reader (`data/`).
  Also the shader binaries (`shader/`), read as stored: `babel::spirv`, the `babel::dxil` container, and LLVM bitcode in two layers.
  `babel::llvm` is the version-free bitstream, and `babel::llvm37` the LLVM 3.7 module DXIL froze; a later LLVM is a reader of its own beside it.
  Namespace `babel`.
  Depends on clean-core and nothing else, which is the library's whole contract.
  It also declares `namespace babel` itself — the vocabulary aliases and the fallback recording domain — so `fwd.hh` layers rather than forks.
  See its [readme](libs/data/babel-data/readme.md) and [cheat-sheet](libs/data/babel-data/cheat-sheet.md).
* **`libs/data/babel-serializer`** — the rest of babel: everything that needs more than clean-core.
  Each format parses into an **unopinionated native structure** (read-once, query-friendly, not for insertion), with **opinionated aggregators** ("load an image", "load a mesh") on top.
  Readers take a `cc::read_stream` and parse against its buffered window.
  The exception is one that must hand back zero-copy views of its input: `gltf`, `dds` and `ktx2` take a `cc::pinned_data<byte const>`.
  So far: a SQLite engine wrapper (`data/`), Wavefront OBJ, STL (both containers), glTF 2.0/GLB and FBX readers (`geometry/`), and an OpenType reader (`font/`, TrueType outlines as stored).
  FBX parses through the vendored ufbx and comes back as FBX's own object model, its axes and unit reported rather than applied.
  Also a PNG codec in `babel::png` over the vendored libspng and a JPEG one in `babel::jpg` over the vendored stb, plus fully native Radiance HDR and PFM in `babel::hdr` / `babel::pfm`,
  with the `babel::image` aggregator on top (`image/`) — `u8` samples for JPEG, `u8` or `u16` for PNG, `f32` for the last two.
  `babel::webp` reads and writes still WebP, lossy or lossless, over the vendored libwebp, `u8` like JPEG.
  Native read-only DDS and TGA too: `babel::dds` hands back every mip, layer and cube face as views of the input, and `babel::bcn` decodes BC1 - BC7.
  `babel::ktx2` reads KTX 2.0 the same way, undoing zstd or zlib supercompression level by level, on a scheduler when given one.
  glTF decodes EXT_meshopt_compression over the vendored meshoptimizer decoders, and a caller registers its own extensions with hooks that decode bufferViews and accessors.
  `json_of` hands back any element's own JSON, for what an extension adds.
  The aggregator keeps mip 0 of a DDS, as `u8`, or `f32` for BC6H and the float formats.
  Namespace `babel`.
  Depends on babel-data + typed-geometry.
  **One namespace, two libraries**, split by dependency rather than by topic — which is why `data/` spans both, `sqlite` living up here because of what it *needs*.
  `babel-serializer` is the target to link when in doubt; it links babel-data publicly.
  Its [docs/](libs/data/babel-serializer/docs/_index.md) are babel-wide: [docs/coding-guidelines.md](libs/data/babel-serializer/docs/coding-guidelines.md) owns the conventions both libraries follow,
  and [docs/structure.md](libs/data/babel-serializer/docs/structure.md) is the roadmap across both.
  Early stage.
* **`libs/data/versioned-document`** — structured documents that are versioned, mergeable and verifiable.
  Entities → components → properties, materialized from an immutable content-addressed DAG of ops; property values are a canonical binary codec where equality is byte equality.
  Ships **zero components** — the component set belongs entirely to the application.
  Namespace `vdoc`.
  Depends on clean-core.
  The in-memory library is complete; persistence is versioned-document-file — its [concept docs](libs/data/versioned-document/docs/_index.md#concepts) are the design, one file per concept.
  [docs/decisions.md](libs/data/versioned-document/docs/decisions.md) carries the settled choices and what would reopen each.
  **The edit path is incremental and realtime** — `build(graph, cache)`, `advance_snapshot`, `vdoc::apply` — so a one-entity edit is ~10 µs whatever the document's size.
  [concepts/workloads.md](libs/data/versioned-document/docs/concepts/workloads.md) names the editing shapes that buys, and the one (a fanned drag) it does not.
  **`vdoc::layer_stack` composes several independent histories into one document**, a higher layer replacing a lower one per property path.
  A per-frame computed base, user overrides on top, forced values above those.
  [concepts/layering.md](libs/data/versioned-document/docs/concepts/layering.md) is the design.
  Property granularity is the requirement rather than a refinement, which is why it composes below the typed layer.
* **`libs/data/versioned-document-file`** — the `.vdoc` save format.
  One SQLite file holding a document's op DAG, its refs and snapshots, its embedded assets over deduplicated blobs, and a disposable workspace.
  Namespace `vdoc::file`.
  Depends on versioned-document + babel-serializer (`babel::sqlite`, linked privately).
  Complete: the store and its loader, publishing, the workspace, the content store — assets, blobs, the encoding seam and reclamation — snapshots with pruning, and recovery from an untrusted peer.
  [docs/format.md](libs/data/versioned-document-file/docs/format.md) is the on-disk specification.
* **`libs/data/blob-cache`** — a persistent, multi-process cache for expensive derived bytes: `(namespace, key, version)` → content-addressed blobs in one shared SQLite file.
  In-process singleflight over the whole acquire pipeline, TTLs, and cost-aware eviction; one `cc::threaded_actor` owns the connection.
  Everything follows from one invariant: **deleting all cache data can never affect correctness**, so a storage failure is a miss and never an error.
  Namespace `bcache`.
  Depends on clean-core, plus babel-serializer privately for `babel::sqlite`.
  See its [docs/design.md](libs/data/blob-cache/docs/design.md).
* **`libs/graphics/shaped-graphics`** — graphics-API wrapper: `context`, `command_list`, GPU resources, over per-backend static libs.
  dx12 and vulkan cover the whole surface; webgpu covers it but the ray-tracing pipeline, on wasm over emdawnwebgpu, and never blocks.
  **Ray tracing is two features**, `sg::feature::ray_query` and `raytracing_pipeline`; webgpu has ray queries alone, as a software polyfill `ctx.implementation_of` reports `emulated`.
  dx12 runs on the D3D12 Agility SDK where it was fetched, and on the system runtime otherwise; `SG_HAS_AGILITY` (1/0) says which.
  On an Intel GPU it defaults to the system runtime, since Intel's driver recompiles every shader of an Agility process; `SC_DX12_RUNTIME=agility` overrides.
  So does AMD's iGPU driver 32.0.21042.62, whose D3D12 faults on the SDK once a Vulkan device shares the process.
  `SC_DX12_RUNTIME=system` keeps a process off it; every test process on an Intel GPU stays off it, since Intel's driver there compiles every shader anew.
  Fetching it is a choice nothing makes for you: `uv run extern/agility/fetch-agility.py --accept-license`.
  **metal** covers it too, on Metal 4 (macOS / iOS 26 floor, Apple silicon): windowed and headless presentation, ray tracing, and GPU timestamps.
  opengl and webgl are intended tiers with no backend yet.
  **One `sg::sampler` picks dx12's mip level on every backend**: NVIDIA's vulkan driver samples anisotropic mips up to a quarter level too coarse, and the vulkan backend biases that away.
  [docs/concepts/anisotropic-lod.md](libs/graphics/shaped-graphics/docs/concepts/anisotropic-lod.md) is why; shaped-rendering's `tools/lod-probe` measures it on any machine.
  Also home to the **render-routine framework** (`sg::render_routine`, per-context `ctx.routines`) — concrete routines live in shaped-rendering.
  Namespace `sg`.
  Depends on clean-core + typed-geometry.
  Early stage — see [docs/graphics.md](docs/graphics.md).
* **`libs/graphics/shaped-shader-compiler-dxc`** — a lean DXC wrapper: HLSL → `sg::compiled_shader` (bytecode + reflection), plus an async content-keyed cache.
  Namespace `ssc::dxc`.
  Depends on shaped-graphics.
  Windows-only, and built only once `extern/dxc` has fetched DXC.
* **`libs/graphics/shaped-shader-compiler-msl`** — the Metal wrapper: MSL → `sg::compiled_shader` (a metallib, or MSL source where Apple's separately-installed Metal toolchain is absent).
  Reflection reads the source text, because a metallib carries none and Metal's own reflection needs a device and a built pipeline.
  Namespace `ssc::msl`.
  Depends on shaped-graphics.
  Apple-only, and built there **unconditionally** — the toolchain is a run-time lookup rather than a configure gate, since one arm needs no toolchain at all.
* **`libs/graphics/shaped-shader-library`** — shader packages + hot reloading:
  any target declares its shaders via `sc_add_shader_package` and gets typed C++ symbols; `acquire(ctx)` returns bytecode in a format that context accepts.
  A package is written in HLSL, WGSL, MSL or **SGL**, and an SGL package is one source for dx12, vulkan, webgpu and metal.
  `slib::create_sgl_compiler(inner)` is that edge: sgl's pipeline as `preprocess`, then the DXC, WGSL or metal compiler that was there already.
  An SGL `@raytracing pipeline` generates its pipeline description and shader table, with no index written by hand.
  Hit groups or callables it leaves `.host` compile from SGL at run time — [docs/raytracing-pipelines.md](libs/graphics/shaped-shader-library/docs/raytracing-pipelines.md).
  Namespace `slib`.
  Depends on shaped-graphics, plus shaped-graphics-language privately.
  The compiler edges are optional: shaped-shader-compiler-dxc where DXC exists, shaped-shader-compiler-msl on Apple — **sg does not depend on it**.
* **`libs/graphics/shaped-rendering`** — concrete render routines on top of sg's routine framework (mipmap gen, tonemapping, texture compression, …).
  `sr::flip_routine` is FLIP, the perceptual difference of two displayed images, held in tests to NVIDIA's reference.
  Namespace `sr`.
  Depends on shaped-graphics + shaped-shader-library (routines acquire their shaders through it), plus the vendored `imgui` bundle (Dear ImGui + ImPlot + ImGuizmo).
  Also on babel-serializer, since Slug reads fonts through `babel::font`.
  Hosts the **Dear ImGui renderer** (`sr::imgui_context` + `sr::imgui_routine`), drawn entirely through sg — see [docs/imgui.md](libs/graphics/shaped-rendering/docs/imgui.md).
  Hosts **Slug**: shapes and text drawn on the GPU from their outlines — `sr::slug_routine` over a caller-owned `sr::slug_atlas`, depth-tested where the scope has depth.
  Its coverage is SGL module `slug`, which sr exports, so any pixel shader that `use`s it can draw a shape on a surface — [docs/slug.md](libs/graphics/shaped-rendering/docs/slug.md).
  A trace meets shapes too: `sr::build_slug_blas` makes them quads in the scene's own structure, and `slug.decide` is the any-hit that cuts them, inline or in a hit group.
  Hosts **reconstruction**: `sr::reconstruct_routine` denoises, then upscales with AMD FSR 3.1 on any GPU.
  AMD's host code is driven through sg — [docs/reconstruction.md](libs/graphics/shaped-rendering/docs/reconstruction.md) is the design.
  sr is also home to the **window abstraction** (`sr::window_system` / `sr::window`) — SDL3-backed, leaking no SDL into its API, feeding `sg::swapchain_description` a native handle.
  The API is always present; without a backend (SDL3 not fetched) `window_system::try_create` fails instead of the types disappearing.
  `SR_HAS_WINDOW` (1/0) says whether a backend was compiled in.
  sr also hosts the **denoise members**, the vendor ones included: `SR_HAS_DLSS` (1/0) says whether NVIDIA's SDK was fetched.
  **That fetch is on request and nothing performs it for you** — `uv run extern/dlss/fetch-dlss.py` — because its license is NVIDIA's rather than one a build accepts on anyone's behalf.
* **`libs/graphics/shaped-xr`** — sg rendering in a headset through OpenXR: `sxr::system`, `sxr::session` and its frames, Quest 3 over Quest Link first.
  The runtime dictates the GPU, so `system::create_context` makes the sg context to its spec, on vulkan or dx12.
  A frame is one image of a layer an eye, color and depth, so view instancing draws both eyes in one pass; passthrough is the runtime's own layer.
  **Views are in tg's frame**: OpenXR's right-handed space is converted at the session's edge, and no public header names an OpenXR type.
  Namespace `sxr`.
  Depends on shaped-rendering, plus the fetched OpenXR loader and an sg backend where the build has them.
  [docs/design.md](libs/graphics/shaped-xr/docs/design.md) has the decisions; `uv run dev.py example xr-cube --window` puts the cube in the headset.
* **`libs/graphics/shaped-animation`** — skeletal animation on the CPU: skeletons, clips, poses sampled and blended, and linear blend skinning.
  `sanim::load_gltf` reads a skinned model, its clips and its mesh through babel's glTF reader.
  Namespace `sanim`.
  Depends on clean-core, typed-geometry and babel-serializer.
* **`libs/graphics/shaped-graphics-language`** — SGL, our own shading language, and its whole toolchain in one library: compiler, linter, language server.
  One `.sgl` source compiles to readable shader text for dx12, vulkan, webgpu and metal, and slib's SGL compiler edge is what calls it.
  [examples/graphics/sgl-cube](examples/graphics/sgl-cube/shaders/cube.sgl) draws one on dx12, vulkan, webgpu and metal, from that one source.
  SGL has generics and ray tracing: inline traces on all four backends (emulated on webgpu), and ray-tracing pipelines on the other three.
  **SGL has modules**: `use view` reaches what the `.sgl` files declaring `module view` in a module directory declare, always as `view.name`.
  A shader package exports one with `module:view`, whose bindings the host reaches as `sgl_modules::view::frame`, one group serving every pipeline that lists it.
  **SGL has sum types**: `case` inside a `struct` declares a variant, told apart by a tag the compiler places or by `@when` over the struct's own fields, and `is` narrows.
  Every target and the host see one carrier struct; [checking.md](libs/graphics/shaped-graphics-language/docs/spec/semantics/checking.md#structs-with-cases) is the language.
  **To write SGL**: [docs/spec/](libs/graphics/shaped-graphics-language/docs/spec/_index.md) is the language.
  `uv run dev.py run sgl -- emit <file> --entry <name> --target <t>` shows what a shader becomes.
  **A rule of the language is tested as a `test` in a corpus file** under `tests/corpus/`, run by `uv run dev.py run sgl -- test <file>`; a C++ `TEST` is for what SGL cannot say yet.
  The compiler carries a deliberately thin slice of the language so far, and everything else is the one diagnostic `unsupported-yet`, never a guess.
  **To work on the compiler**: [docs/architecture.md](libs/graphics/shaped-graphics-language/docs/architecture.md) is the map.
  `prelude/builtins.sgl` is generated from the C++ builtin registry and checked by `dev.py check`, so never edit it by hand.
  **`sgl lsp` is the language server**, a shallow shim that translates what the library answers into LSP; the VS Code extension in `tools/vscode-extension/` is its client.
  [docs/lsp.md](libs/graphics/shaped-graphics-language/docs/lsp.md) is its design.
  Namespace `sgl`.
  Depends on clean-core alone, which must stay so: an editor links it to parse.
  Early stage.
* **`libs/graphics/shader-analysis`** — what a shader binary costs, read off the binary: operations by kind, register pressure, critical paths, and a diff of two modules.
  Namespace `shan`.
  Depends on clean-core + babel-data, whose readers parse the formats as stored; shan says what they mean.
  **Its metrics compare two modules of one entry point, SGL's own against DXC's above all; they model no GPU.**
  SPIR-V and DXIL alike; `uv run dev.py run shan -- diff native.dxil dxc.dxil` is the command line.
* **`libs/graphics/shaped-viewer`** — professional, RTX-enabled visualization renderer with a dev-friendly API.
  Namespace `sv`.
  Depends on shaped-rendering, plus babel-serializer for the asset importer, and clean-net on the web, where `load_async` fetches.
  A first vertical slice today: path-traced views blitted into a window.
  Every shader is SGL, so the trace runs on dx12, vulkan and metal; the default context and the examples are dx12's on Windows and metal's on Apple.
  **A material type is an SGL fragment** (`sv::material_type::shader`), generated into one hit group per permutation.
  **`sv::asset_loader` reads glTF, OBJ, STL and FBX into a CPU-side `sv::asset_data`** — it holds no device, opens no file, and resolves every uri through a settable hook.
  A mesh exists in two forms: `sv::mesh` is what a caller holds — pinned payloads plus the resources minted for them, with `is_ready` — and `sv::resident_mesh` is that mesh as ids alone.
  **Drawings are Slug shapes**: flat on a canvas, over a scene, as annotations — and as decals, which the tracer paints into the surfaces they are projected onto.
  [docs/canvas.md](libs/graphics/shaped-viewer/docs/canvas.md) is the design.
  [docs/asset-loading.md](libs/graphics/shaped-viewer/docs/asset-loading.md) is the design and the phasing.
  **`shaped-view` is the standalone viewer** over all of it: models from the command line or dropped onto the window, side by side.
  `uv run dev.py install shaped-view` makes it what a double-click on `.obj`, `.stl`, `.gltf` or `.glb` opens.

Supporting directories:

* **`tools/`** — `dev/` (Python build/test machinery behind [dev.py](dev.py);
  see [docs/dev-py-driver.md](docs/dev-py-driver.md)), `bin/` (checked-in binaries, e.g. `diag-launcher.exe`), `cmake/` (repo-wide build config modules), `lint/` (the clang-tidy gate whitelist),
  `shaped-linter/` (our own C++ linter — own lexer + parser, no LLVM; see [its readme](tools/shaped-linter/readme.md) — run via `dev.py lint shaped`),
  `review/` (the review tool behind [review.py](review.py) — see [its readme](tools/review/readme.md)),
  `issues/` (the in-repo issue tracker behind `dev.py issues` — see [docs/guides/issue-tracking.md](docs/guides/issue-tracking.md)), and `instruction-tracer/` (a C++ tool —
  see [its readme](tools/instruction-tracer/readme.md) — that records what optimized code actually executed; drive it via `dev.py assembly trace`).
* **`docs/`** — repo-wide docs; start at [docs/_index.md](docs/_index.md).
* **`dev.py`**, **`CMakeLists.txt`**, **`CMakePresets.json`** — build entry points.

A library depends only on lower libraries (plus its own external deps). No upward or cyclic dependencies.
The one exception is **nexus**, the test and app harness: it is a leaf nothing links but test binaries, so it may depend on any library.
Each entry above names what it depends on, and the `CMakeLists.txt` files are the ground truth.

---

## Hard rules

* **Dependency direction.** No upward or cyclic dependencies.
  Shared API usually belongs in a lower library.
* **`.clang-format` is authoritative.** Source must not change under it (requires clang-format >= 22); it wins over prose docs.
  `.clang-tidy` is still being calibrated — treat its warnings as advisory, not gospel.
* **Building or testing requires the `building-and-testing` skill.** Activate it before the first `dev.py` build/test in a session, and don't drive `dev.py` from memory.
* **When dev.py refuses for lack of disk space, stop working and escalate to the user** (lib/core/disk_guard.py): it usually needs them, and lowering the floor is not yours to decide.
* **Never run a nexus binary's tests directly** — go through `uv run dev.py test`, which passes `--tests`.
  A nexus binary run with nothing selected runs its default `APP` or `COMMAND`, or lists what it holds; test binaries are still named `*-test` by convention.
  dev.py finds them through the `nexus-binaries.json` manifest configure writes, not the name — `sc_nexus_binary` in [NexusBinaries.cmake](libs/base/nexus/cmake/NexusBinaries.cmake).
* **Example binaries are named `*-example`.** Run one example with `uv run dev.py example <match>`, never the binary directly.
  Examples build everywhere and are executed by nobody automatically — see [docs/guides/examples.md](docs/guides/examples.md).
* **shaped-core is in beta through 2026 and likely most of 2027 — don't preserve compatibility on your own initiative.**
  When a lower library gains the real capability, replace every use site; never leave a near-empty shim forwarding to it because a break felt risky.
  **Never introduce a new version of one of our file formats** (`.vdoc` above all) — that is a question, not a migration you write unprompted.
  When a change breaks something, **ask whether compatibility must be preserved**; most current work is on unreleased features, so the answer is usually no.
  See [Stability & Evolution](docs/coding-guidelines.md#stability--evolution).
* **Absolute paths are never baked into binaries** ([Build Configurations](docs/coding-guidelines.md#build-configurations)).
  A source-tree directory goes through `sc_target_source_paths` and `nx::source_path`, and `check`'s `abspaths` gate holds the line.
* **Work goes straight to `main`** (see Git workflow).
* **When everything points at a driver, runtime or compiler bug, reduce it to a standalone repro in [docs/bugs-external/](docs/bugs-external/_index.md),**
  then work around it or skip it keyed to what was measured, and link the two — the procedure is that index's.
  Before preparing a vendor report, check the installed driver or compiler against the vendor's newest release, and reproduce on it.
* **Never wait for CI.** Push and move on; a red run is fixed after the fact, directly on `main`.
* **No force-push to `main`.**

---

## The libraries are living — surface missing pieces

Every library is **usually mid-growth**: the current API is a snapshot, and some (e.g. typed-geometry) are early stage.
When a task is best served by **extending a lower library** — a type or capability that belongs in shaped-core rather than the caller — treat growing it as a first-class option.

* **During planning, surface it.** If a task wants a library extension (e.g.
  culling that really wants a `tg::frustum` plus intersection logic), call out what's missing, which library it belongs in, and its rough shape — the user chooses to grow it now or defer.
* **During implementation, flag what emerges** — as soon as it blocks you, or at the end.
* **Workarounds are allowed but must be marked** as temporary, naming the library extension that would replace them — so the user makes the grow-vs-work-around call deliberately,
  not by a silent local hack.

---

## Build & test (essentials)

**Activate the `building-and-testing` skill before your first build or test in a session.**
It carries the non-obvious rules that keep the loop correct, and [docs/guides/building-and-testing.md](docs/guides/building-and-testing.md) is the full reference behind it.

[dev.py](dev.py) is the only way to build and test.
Run it from the repo root, **without piping output** — the output is terse by design, and a pipe reports its own exit code, masking a failure as success.

```bash
uv run dev.py test "<pattern>"   # auto-build + run just the matching test(s)
uv run dev.py test               # build + run the full suite
uv run dev.py build [-t <target>]
uv run dev.py example <match>    # build + run exactly one example (no arg lists them)
uv run dev.py format             # clang-format our C++ sources in place
uv run dev.py lint clang-tidy    # run the clang-tidy whitelist gates
uv run dev.py lint shaped        # run shaped-linter's own rules
uv run dev.py check --fix        # run pre-commit checks, auto-fixing what's safe
uv run dev.py deps list          # external dependency pins, and what upstream offers now
uv run dev.py doctor             # sanity-check the toolchain
```

**Run `uv run dev.py lint shaped --dirty-only` once your first bigger chunk of work lands** — don't save it for the pre-commit gate.
"Bigger chunk" means the *first* substantial file, not all of them: one doc, one header, one implementation.
This binds prose exactly as it binds code, and prose is where it is most often skipped.
Writing several `.md` files before linting any of them turns a habit into a sweep, because the same reflex repeats in every file.
Linting the first one calibrates the rest.
[docs/guides/prose.md](docs/guides/prose.md) is the workflow around it, including what `--fix` will and won't do for you.

**Before pushing, run `uv run dev.py check --fix`** — the pre-push gate, and manual rather than a git hook.
`uv run dev.py ship` is that gate plus the pull and the push as one command, submodules with unpushed work and their bump included, and the way to end a piece of work;
it refuses uncommitted work, reruns the static gates on top of a merge the remote forced, and gives up after three rounds.
It runs the clang-tidy gates, shaped-linter, clang-format, a full-repo cross-reference check, then the test suite; `--no-test` skips that tail and `--list` shows the registry.
The order is a correctness property rather than a listing convention, and [Pre-commit checks](docs/guides/building-and-testing.md#pre-commit-checks) says why.

**Builds and tests go through the ccs build server wherever it is installed**, here and in every project built on shaped-core; `--no-server` or a checkout's `dev.toml` turns it off.
`dev.py` is quiet by default and logs each step under `build/<preset>/run-logs/`.
The loop is **run `dev.py`, then diagnose with `repo_tools`** — `build_diag` after a build, `test_diag` after a test, using the selector dev.py printed.

---

## Build flags / presets

* **C++23**, all targets 64-bit.
* Default preset per platform: `relwithdebinfo-clang` (Windows), `relwithdebinfo-linux-clang` (Linux), `macos-arm-llvm-relwithdebinfo` (macOS).
* **`--preset` is a per-subcommand flag — it goes *after* the subcommand**: `uv run dev.py test --preset release-clang`.
* `uv run dev.py list-presets` / `list-targets` show what's available.
* `relwithdebinfo-*` has `CC_ASSERT` **on**; `release-*` has it **off**. If you touch assertion-gated code, build a `release-*` preset too.
* **No precompiled headers**: incremental rebuilds after header edits matter more than the cold-build gain ([build-times](docs/notes/build-times.md#precompiled-headers-removed)).
  Every TU includes what it uses.
* `SC_EXAMPLE_BACKEND` (default `auto`) picks the graphics backend the `*-example` binaries build against: `auto`, `dx12`, `vulkan`, `metal` or `webgpu`.
  `auto` takes dx12 wherever there is one, so the setting exists to reach the vulkan arm — building `rotating-cube` both ways is how one HLSL source is shown to serve both.
  `sgl-cube` is the same cube from one SGL source, on every backend.
  `uv run dev.py example <match> --example-backend vulkan` is how to reach one: the flag redirects the build directory per backend, the way `--toolset` does, so the default build is never touched.
  **Every graphical example reads it**: a backend that was not built is a configure error, and one an example does not support gives a stub target that says so and exits non-zero.
  See [docs/platforms.md](docs/platforms.md#example-backend-sc_example_backend).
* `SC_BUILD_TESTS` / `SC_BUILD_TOOLS` / `SC_BUILD_EXAMPLES` gate the `*-test` binaries, `tools/` and the `*-example` binaries.
  All default to ON for a top-level build (the normal flow) and OFF when shaped-core is consumed via `add_subdirectory`.
  `SC_BUILD_LINTER` (default: `SC_BUILD_TOOLS`) is shaped-linter alone, which a consuming project builds for `dev.py lint shaped`.
  `SC_BUILD_SGL` (default: `SC_BUILD_TOOLS`) is the `sgl` tool alone, which a consuming project with SGL shader packages needs at build time.
* `SC_THREADS` (default ON) is the repo-wide threading knob → clean-core's `CC_HAS_THREADS`.
  **No API is gated on it** — threaded types keep their full surface and fall back to running on the calling thread, so never `#if` a declaration away.
  OFF is a whole-build switch, never per-target, and CI and `check --all-presets` run a `singlethreaded-*` preset so both modes stay exercised.
  **OFF is refused on Apple targets**: metal takes command-buffer completion on a dispatch queue Apple owns, which the flag cannot remove, so that build would not be single-threaded.
  The refusal is keyed on the target, so a Mac building the `emscripten-*` presets still gets the unthreaded mode — and there is no macOS `singlethreaded-*` preset.
  See [docs/platforms.md](docs/platforms.md#threading-sc_threads).
* `SC_X64_LEVEL` (default `v3`; `v2` on Android) is the x86-64 feature level **every** function may assume → `-march=x86-64-vN` / `/arch:` and `CC_X64_LEVEL`.
  A floor, not a ceiling: anything above it is clean-simd's dispatched kernels, never this switch.
  `v2-avx` is `v2` plus AVX without AVX2, matching a consumer built for AVX alone → `CC_X64_LEVEL` 2 and `CC_X64_AVX`; the `v2-avx-msvc` preset builds it.
  `v3-adx` is `v3` plus ADX (`adcx`, `adox`), in no psABI level → `CC_X64_LEVEL` 3 and `CC_X64_ADX`, and `__ADX__` from `-madx`.
* The build-wide ABI settings (`CC_DEBUG`, `CC_SINGLE_THREADED`, `CC_X64_LEVEL`, …) are no compile definitions.
  They are clean-core's generated `clean-core/build_config.hh`, which `macros.hh` includes first.
* `SC_LIBRARIES` (default empty, every library) builds a subset: the named libraries, their shaped-core dependencies, and nexus only where tests, tools or examples are built.
  The dependency table is [tools/cmake/Libraries.cmake](tools/cmake/Libraries.cmake), and configure fails where a library links what its row does not name.
* `SC_INSTALL` (default OFF) adds install rules and the `shaped-core` CMake package (`find_package(shaped-core)`, `shaped-core::<library>`) — [tools/cmake/Install.cmake](tools/cmake/Install.cmake).
  `uv run tools/install-test/install-test.py` installs a subset and builds a consumer against it.
  `SC_WASM_SIMD` (default ON) is the wasm counterpart, `-msimd128`.
  See [docs/platforms.md](docs/platforms.md#x86-64-feature-level-sc_x64_level).
* **Floating-point contraction is off on every compiler, and there is no switch for it** — like fast-math, shaped-core does not support it.
  Write `mul_add` or `std::fma` where a fused result is wanted; see [docs/platforms.md](docs/platforms.md#floating-point-contraction-is-off).
* `SC_MIMALLOC` (default ON) picks what backs `cc::default_memory_resource` → clean-core's `CC_HAS_MIMALLOC`.
  OFF points it at `cc::system_memory_resource` and links no mimalloc, which is what lets a sanitizer see through our allocations — so the `sanitize-*` presets set it OFF.
  Independent of `SANITIZE`, and no API or layout changes with it; only in-place resize does, since the system resource always declines.
  See [docs/platforms.md](docs/platforms.md#default-allocator-sc_mimalloc).
* `SC_SOURCE_SITES` (default `FULL`; `OPAQUE`, `OFF`) is what a `cc::source_location` keeps → clean-core's `CC_SOURCE_SITES`: strings, the site's code address only, or nothing.
  `OPAQUE` is no source file or function in the binary, every site resolvable through the build's debug info.
  **The clang development presets build at `OPAQUE`**, so moving lines changes only debug info; `release-*` and the `singlethreaded-*` presets keep `FULL`.
  `dev.py test` resolves a failed run's `module+0xoffset` sites to `file:line (function)` and the source line.
  Whole-build, since it changes `cc::source_location`'s layout; see [docs/platforms.md](docs/platforms.md#source-sites-sc_source_sites).
* `SC_AGILITY_PREVIEW` (default OFF) builds dx12 against the pre-release Agility SDK, for clustered geometry and partitioned TLAS → `SG_HAS_AGILITY_PREVIEW`.
  **Development only**, since its terms forbid shipping it.
  `--agility-preview` gives it a build directory of its own; see [docs/platforms.md](docs/platforms.md#preview-agility-sdk-sc_agility_preview).
* `SC_FROZEN_SHADERS` (default OFF) is the shipping mode for shaders: no shader file read, no hot reload, and recorded bytecode embedded where an executable asks with `sc_embed_shader_bundle`.
  A miss still compiles from the embedded sources, so DXC still ships; the `frozen-clang` preset sets it.
  See [frozen-shaders](libs/graphics/shaped-shader-library/docs/frozen-shaders.md).
* `SC_SHADER_DIAGNOSTICS` (default: on unless `SC_FROZEN_SHADERS`) is whether a shader's `print` and `assert` reach the log → `SG_SHADER_DIAGNOSTICS`.
  SGL writes them as records into a debug window sg binds, reads back after the epoch and logs, so a failed GPU assert fails a test.
  See [docs/platforms.md](docs/platforms.md#shader-diagnostics-sc_shader_diagnostics).
* `SC_SHADER_UNDEFINED` (default `NONE`; `ABORT`, `REPORT`, `DEFINE`) is SGL's robustness profile: what an integer division by zero or an index past an array or a buffer does.
  `REPORT` logs it as a failed shader assert at the `.sgl` line and ends that invocation, `ABORT` only ends it, and `DEFINE` gives it WGSL's value and goes on.
  See [docs/platforms.md](docs/platforms.md#operations-with-no-value-sc_shader_undefined).
* `SC_CHECK_WIDE_ARITH` (default OFF) checks typed-geometry's `fixed_int` claims — a result width, a shift amount — at runtime → `TG_CHECK_WIDE_ARITH`.
  Off in every preset, since the checks sit in predicate hot loops: a build dir configured with it ON runs them, now and then, and neither `check` nor CI does.
  See [docs/platforms.md](docs/platforms.md#wide-arithmetic-checks-sc_check_wide_arith).
* `SC_SIMD_EXHAUSTIVE_TESTS` (default OFF) tests clean-simd at every lane width instead of one 256-bit type per element → `CIMD_EXHAUSTIVE_TESTS`; the clang `debug-*` presets turn it on.
  See [docs/platforms.md](docs/platforms.md#exhaustive-simd-tests-sc_simd_exhaustive_tests).
* `SC_CHECK_GEOMETRY_SPECIAL_CASES` (default OFF) logs each special case a typed-geometry query assumes away — collinear lines, a ray in a triangle's plane → `TG_CHECK_SPECIAL_CASES`.
  The clang `debug-*` presets turn it on, so a test that feeds one on purpose declares it with `nx::expect_warning`.
  See [docs/platforms.md](docs/platforms.md#geometry-special-case-checks-sc_check_geometry_special_cases).
* `SC_ASYNC_AMBIENT_TRACE` (default OFF) lets nexus name who still holds a test's context when it reports leftover async work → `CC_ASYNC_AMBIENT_TRACE`.
  Off, nothing is paid; on, every context release pays a load and a compare; off in every preset, like `SC_CHECK_WIDE_ARITH`.
  See [docs/platforms.md](docs/platforms.md#who-holds-a-tests-context-sc_async_ambient_trace).

---

## Strong guidelines

Guidance, not invariants — use judgment.

* **File size ~200–800 lines.** Cohesion over count.
  Above ~800, usually too many responsibilities; two 150-line files always read together are often better merged.
* **Directory branching ~5–15 direct entries.** Past ~15, split by responsibility (by topic, not alphabetically) or merge tightly-coupled files.
* **Tests stay fast.** Flag slow ones rather than landing them silently.
  **No deliberate waiting:** wait for a condition, never for a duration, and test a timeout by injecting a clock.
  An expensive test narrows itself for the default run under `nx::is_thorough()` — [test-runtime](libs/base/nexus/docs/test-runtime.md).
  It narrows further under `nx::is_smoke()`, which `check --all-presets` passes to every preset but its default.
  **A timeout flake is resolved by testing the same things with smaller numbers and fewer cases**, and by the low-hanging performance the test exposes, not by a longer timeout.
* **Codify non-obvious edge cases as tests.** A test that pins a subtle invariant is nearly as valuable as one that catches a bug.

---

## Style preferences

Authority: [docs/coding-guidelines.md](docs/coding-guidelines.md) (design + conventions) and `.clang-format` (formatting).
Below is what you apply before you have read anything else; the reasoning and the worked examples are the guidelines'.

* Namespaces `lower_case` (`cc`, `nx`); types / functions / variables `snake_case`;
  template parameters `UpperCase`; macros `UPPER_CASE`; private members `_snake_case`.
* The internal-details namespace is **`impl`** (e.g. `cc::impl`), **never** `detail`.
  Internal-only headers live under an `impl/` subfolder.
* **East const** (`T const`, `span<T const>`); pointers bind left (`T const* p`).
* 120-column limit, Allman braces, 4-space indent.
* `.hh` for headers, `.cc` for implementations; headers compile standalone.
* **Avoid `std::`** — reach for the `cc::` equivalent.
* Prefer explicit data flow, value types and composition over deep inheritance.
  Avoid hidden global state, speculative abstraction and large "manager" classes.
* **Almost-always-auto.** Never constructor-init a variable.
  `auto const p = tg::pos3f(x, y, z);`, not `tg::pos3f const p(x, y, z);`.
* **Designated initializers first.** Don't declare a struct and then fill it field-by-field — write `f({.a = …, .b = …})`.
  A description used once belongs *in* the call; name a local only when it's reused or genuinely long.
* **Bare `sizeof(T)`** at call sites — no `cc::isize(sizeof(T))` armor.
  If a linter complains, silence the check in `.clang-tidy`; don't decorate the code.

### Prose — one semantic point per line

The rule itself, with good and bad examples, is [docs/coding-guidelines.md](docs/coding-guidelines.md#prose-style--one-semantic-point-per-line).
The workflow around it — running the linter, and when a pile of findings becomes a rework — is [docs/guides/prose.md](docs/guides/prose.md).
What binds you while writing:

* **Never reflow prose into a justified block.
  A new point starts a new line.**
* **American English**: `color`, not `colour`; `meters`, not `metres`; `center`, `gray`, `behavior`, `neighbor`, `-ize`.
  Identifiers and prose alike, in new code; existing names change only with an API decision.
* This binds **all prose we write**, whatever the language it sits in: `///` and `//` comments, `#` comments in CMake and Python, docstrings, commit messages and PR descriptions.
  And **every `.md` file in the repo** — docs, readmes, cheat sheets, this file, skill files.
  Build files are not exempt either.
* **A line ends because the point ends — never because a column was reached.** There is no fill column: don't wrap at 80, 100 or 120 out of habit.
* Line length is free — typically 20–150 chars, **hard ceiling 200**. A point that long usually holds two: split at the seam instead of wrapping.
  The 120-col limit binds code, not prose.
* **A short orphan line is the tell.** A line carrying only a few trailing words of the line above means you wrapped early — join them.
* A sentence that ends mid-line, with the next point starting on that same line, is the other failure mode.
  The first words of each line must give the shape of the passage.
  In a bullet list this shows up as `- **Lead.** Sentence one. Sentence two.` — one bold lead plus one sentence is fine, a second sentence starts a new line.
  It is the single most common way to trip the rule, because it reads perfectly well and still hides the second point.
* **Lint the first substantial file you write, not the fifteenth** (`uv run dev.py lint shaped --dirty-only`).
  A prose reflex repeats itself in every file, so linting early is a correction and linting late is a sweep.
* Front-load the surprising part.
  Preconditions, ownership, threading and edge cases outrank restating the signature.
* `///` for type/member docs, `//` for inline.
  **No Doxygen / Javadoc / XML-doc tags** (`@param`, `\return`, `<summary>`, …) — API docs aren't generated here.
* State constraints as *what must hold*: "size must be >= 0", not "asserts on negative size".
* Comment only a constraint a reader could be *wrong* about — an invariant, precondition, ordering/aliasing dependency, correctness pitfall.
  **Litmus test:** if the sentence would read naturally in the commit message or PR description, it belongs there, not inline.
* **Cut the backstory by default** — no justification or narration, and above all no cross-module causal annotation, which ages into a lie nobody rechecks.
  A genuine Chesterton's fence is rare enough on this tree (roughly 20:1 against) to be the exception you argue for.
* No comments on trivial getters / one-liners.
* **More than a couple of findings on one topic is a rework, not a run of local edits** — that is the `reworking-prose` skill's job.

### The style is evolving — don't retrofit the whole repo

Much of the codebase predates the current rules — reflowed comments, `T x(args);`, field-by-field struct filling.
That is history, not a counter-example.

* Write **new** code in the newest style, always.
* **Never proactively convert** untouched code.
* **Migrate drive-by** what you are already editing — the function *and* its doc comment.
  Editing a file doesn't mean sweeping the file; never sweep neighbors.
* Keep the guidelines **current**: a newly agreed convention is recorded in the same change, here and in `docs/coding-guidelines.md`, the library-local guidelines, and the affected cheat sheets.
* Keep wording the user deliberately set.

Helper scripts (Python): uv-run shebang with PEP 723 inline dependency metadata, matching [dev.py:1-5](dev.py#L1-L5); invoke as `uv run <script>.py`.
Every script declares `requires-python = ">=3.14"`, the one floor the repo's Python has.

---

## Docs

* Repo-wide docs live in [docs/](docs/_index.md); start at [docs/_index.md](docs/_index.md), guides at [docs/guides/](docs/guides/_index.md).
* New docs go in the matching folder with **kebab-case** names.
* When a change touches public API, behavior, hard rules, layering, build flags, or the developer workflow — update the relevant doc in the same change.

---

## Agent skills

Invokable session tooling lives in [.claude/skills/](.claude/skills/). Worth calling out here:

* **`/building-and-testing`** — drive `dev.py` and the `repo_tools` `build_diag` / `test_diag` diagnostics.
  See [docs/guides/building-and-testing.md](docs/guides/building-and-testing.md).
* **`/issue-tracking`** — file, find, claim and close issues: markdown files in any `docs/issues/` folder, driven by `dev.py issues`.
  See [docs/guides/issue-tracking.md](docs/guides/issue-tracking.md).
* **`/reworking-prose`** — rework the comments and docs around a topic wholesale, landing every rewrite in one `dev.py lint prose-apply` pass.
  Use it whenever prose findings pile up, a guideline changes, or a surface needs more documentation than it has.

---

## Exploring the codebase

Use the `repo_tools` MCP server (`file_structure`, `repo_view`, `repo_search`, `repo_structure`, `build_diag`, `test_diag`) for exploration and code reading — it replaces shell browsing (`ls`, `cat`,
`grep`/`rg`, `head`/`tail`,
`find`). Prefer `repo_search` / `repo_structure` / `file_structure` over `Grep` / `Glob` (they rank and budget for this repo). `Read` is still right for focused slices of a file;
`repo_view` for commit/diff content `Read` can't reach.

Scope `repo_search` / `repo_structure` with a single gitignore-style `path` selector — subtree and filename globbing, comma-OR'd: `path=libs/`, `path=*.hh`,
`path=libs/**/*.hh`.
Subtract noise with `exclude=` (or a `!`-prefixed term).
`matching=smart` by default (case- and separator-insensitive); `matching=exact` for verbatim.

---

## Cheat sheets

Each library has a fast-recall API cheat sheet at `libs/<category>/<lib>/cheat-sheet.md`: every important symbol with a one-line return-type or intuition comment, plus common gotchas.
**Before any code work, skim the cheat sheet for the library you're touching and its key dependencies** — almost always the two foundational sheets:

* [clean-core](libs/base/clean-core/cheat-sheet.md) — replaces most `std::`
  (`cc::vector`, `cc::string`, `cc::optional`, `cc::result`, …), so relevant to nearly any C++ change.
* [nexus](libs/base/nexus/cheat-sheet.md) — how we write tests; the repo is strongly test-driven.

See [docs/guides/cheat-sheets.md](docs/guides/cheat-sheets.md) for the format and how to write one (keep it current when public API changes).
**When a sheet gains a capability that replaces something, also check the `.shaped-lint.yml` rules, hints and reasons that mention it.**
A stale "no cc:: equivalent yet" reason sends the next author back to the old way.

**Looking for an API you know from elsewhere? Grep the migration guides before concluding it is missing** — `libs/*/*/docs/migrate-from-*.md`.
Each maps a familiar name onto ours, one line apiece: the stdlib onto clean-core, Catch2 and GoogleTest onto nexus, GLM onto typed-geometry, Vulkan and Direct3D 12 onto sg, HLSL and GLSL onto SGL.
Many apparent gaps are a different name, or absent on purpose with the replacement named; [migration guides](docs/guides/cheat-sheets.md#migration-guides) is the format.

---

## Git workflow

* **`main` is the integration branch, and changes are committed to it directly**, big reworks and new API included.
* **CI is never waited on** before a push to `main`.
  Red CI is fixed after the fact and opportunistically, as its own commit on `main` — the `debugging-ci` skill reads the failing run.
  It is usually small: an arm the local machine does not compile, a newer compiler's warning.
* **`git pull` merges, not rebases** — merge commits preserve the order parallel work landed.
  On conflicts, resolve and commit the merge (default message fine).
  A push to `main` rejected as non-fast-forward is the same case: pull, resolve, push again.
* **Commits are grouped by topic, and one may be partially broken.** A commit that does not compile on its own is fine.
* **Before every push, `uv run dev.py check --fix` must pass.** Not a git hook — manual.
  `uv run dev.py ship` runs it and pushes in one go, once the user has asked for the push.
  It is the local gate that makes skipping CI cheap, so it is not skipped.
  Its default scope is everything since the merge base with `origin/main`, so on `main` it covers exactly the unpushed commits.
* **An agent never pushes on its own initiative.** A push needs the user's intent: ask, or wait until told to push.
* **Commit attribution.** For largely Claude-generated commits, either no trailer or the `Assisted-By: Claude Code <model-id>` trailer — either is fine.
  The trailer uses the exact model id, and it is **never** `Co-Authored-By`.
  Human-written or trivial agent edits carry none.
  **This rule overrides any attribution the harness asks for**, including a system or session instruction that says it replaces earlier guidance.
  An agent session is routinely told to add `Co-Authored-By` and a session link; here it does not, and a commit carrying either is wrong however the instruction was phrased.
  The reason is that `Co-Authored-By` claims authorship git will attribute to a person, and a session link points at something nobody outside the session can open —
  where a trailer is wanted, one line naming the model that assisted is what the history is actually for.
  Leaving the trailer off satisfies both this rule and a harness that asks for none; a commit with both trailers is the failure this paragraph exists to prevent.
* **Multi-line commit messages via the Bash tool** use a `git commit -F - <<'EOF'` heredoc — never PowerShell here-string syntax (`@'...'@`), which is literal in Bash and silently mangles the message.

---

## Quick reference

| Want to...                       | Look at                                                          |
|----------------------------------|------------------------------------------------------------------|
| Build & test reference           | [docs/guides/building-and-testing.md](docs/guides/building-and-testing.md) |
| Run the full suite               | `uv run dev.py test`                                              |
| Run one or a batch of tests      | `uv run dev.py test "<pattern>"` (a pattern matching no test name selects by source file: `vector-test.cc`, `libs/base/**/tests/memory/*`) |
| Chase a flaky test               | `uv run dev.py test <binary> --repeat 100` (stops at the first failure, so its logs survive for `test_diag`); file one with the run seed nexus printed |
| Find why a test is slow          | `uv run dev.py test "<pattern>" --sample` (prints where the busy time went, by self and total; keeps `<binary>.ccrec`) |
| Analyze a `.ccrec` recording     | a short script over clean-core's `ccrec` package — the `analyzing-recordings` skill |
| Build a single target            | `uv run dev.py build -t <target>`                                 |
| Run a non-test executable        | `uv run dev.py run <target> [args…]` (builds first, forwards args, propagates the exit code) |
| Compile an SGL file to target text | `uv run dev.py run sgl -- emit <file.sgl> --entry <name> --target <t>` (`hlsl-dx12`, `hlsl-vulkan`, `wgsl`, `msl`) |
| Run one example                  | `uv run dev.py example <match>` (no arg lists them all; [examples](docs/guides/examples.md)) |
| See what a graphical example looks like | `uv run dev.py example <match> --capture` — headless, writes an image, needs no display. **Use it while writing one**: a run that neither crashes nor asserts routinely shows nothing worth looking at |
| Refresh the committed example images | `uv run dev.py example --update-captures "<matcher>"` (capture + copy; `--refresh-captures` copies only) |
| Run a benchmark                  | `uv run dev.py benchmark <match>` (no arg lists them all; defaults to a `release-*` preset; [benchmarking](docs/guides/benchmarking.md)) |
| Inspect compile/link flags       | `uv run dev.py info build-flags <target>` (also `link-flags`, `compile-command <file>`) |
| Compile one glob of files, nothing else | `uv run dev.py build --files "libs/**/tests/**/*.cc"` (via ninja, so parallel and no link) |
| Find what a header or TU costs to compile | `uv run dev.py compile-time headers/tu "<glob>"` ([compile-times](docs/guides/compile-times.md)) |
| See a function's codegen         | `uv run dev.py assembly search/show` ([disassembly](docs/guides/disassembly.md)) |
| Resolve a wasm stack after the fact | `uv run dev.py symbolize --obj <sidecar> report.txt` ([platforms](docs/platforms.md#wasm-debug-sidecars-sc_wasm_debug_sidecars)) |
| See what a function *actually ran* | `uv run dev.py assembly trace --target <t> --symbol <s>` ([instruction-tracer](tools/instruction-tracer/readme.md)) |
| Compute test coverage            | `uv run dev.py coverage run` ([docs/guides/coverage.md](docs/guides/coverage.md)) |
| Profile-guided optimization      | `uv run dev.py pgo run` ([docs/guides/pgo.md](docs/guides/pgo.md))               |
| Benchmark / compare two implementations | `BENCHMARK` + `nx::bench::run`, run with `uv run dev.py benchmark <match>` ([benchmarking](docs/guides/benchmarking.md)) |
| Record a tracked metric for PGO  | `PGO_BENCHMARK` + `nx::pgo` — a few stable points, not a benchmarking framework ([docs/guides/perf-results.md](docs/guides/perf-results.md)) |
| Read hardware performance counters | `uv run dev.py profiling counters` ([docs/guides/profiling.md](docs/guides/profiling.md)) |
| Find where a build/test/check run's time goes | `uv run dev.py check --fix --profile <file> --profile-type chrome-tracing` ([profiling a run](docs/guides/building-and-testing.md#profiling-a-run)) |
| Format code (pre-commit)         | `uv run dev.py format --dirty-only`                              |
| Run the clang-tidy gates         | `uv run dev.py lint clang-tidy` (`--dirty-only` in `check`; gates in [tools/lint/clang-tidy-gates.yml](tools/lint/clang-tidy-gates.yml)) |
| Run shaped-linter's own rules    | `uv run dev.py lint shaped [--dirty-only] [--fix]` ([readme](tools/shaped-linter/readme.md)) |
| Bless a stdlib / platform include | add an entry to the library's `.shaped-lint.yml` ([configuration](tools/shaped-linter/docs/configuration.md)); `uv run dev.py lint bless-includes [--write]` regenerates the baseline block |
| The prose / lint workflow        | [docs/guides/prose.md](docs/guides/prose.md)                     |
| Rework a topic's comments/docs   | the `reworking-prose` skill, applied via `uv run dev.py lint prose-apply <plan> [--dry-run] [--stats]` |
| Measure a doc surface's prose    | `uv run dev.py lint prose-stats <path>...` (lines + words, per file and total) |
| See external dependency pins     | `uv run dev.py deps list` (`--offline` for no network; [dependencies](docs/guides/dependencies.md)) |
| Collect third-party licenses     | `uv run dev.py deps licenses` (regenerates [docs/licenses/](docs/licenses/_index.md); `--check` is a `check` gate) |
| Run pre-commit checks            | `uv run dev.py check --fix`                                       |
| File, find or claim an issue     | `uv run dev.py issues new/list/known/claim` ([issue-tracking](docs/guides/issue-tracking.md); the `issue-tracking` skill) |
| Close an issue with the push that resolves it | `uv run dev.py ship --closes <id>` ([issue-tracking](docs/guides/issue-tracking.md#closed)) |
| Browse and triage issues in a browser | `uv run dev.py issues serve` — edits write files only; the page's Commit & push is a separate step |
| Re-check an already-made commit  | `uv run dev.py check --commit <rev>` (a range works too; a single commit means its first-parent diff, so a merge yields all it brought in) |
| Sanity-check the toolchain       | `uv run dev.py doctor`                                            |
| Update a consumer's submodules   | `uv run dev.py submodules sync [--tip \| --bump]` — to the recorded commits (or the branch heads), fast-forwards only, never touches local work ([consuming-shaped-core](docs/guides/consuming-shaped-core.md#keeping-the-submodules-current)) |
| Clone an opt-in companion repo   | `uv run dev.py companions init shader-rosetta` (`list` shows them, `sync` fast-forwards; [building-and-testing](docs/guides/building-and-testing.md#companion-repositories-companions)) |
| Install a repo tool                  | `uv run dev.py install` (lists them; `install sgl-vscode` links the SGL extension, `install emsdk` the pinned Emscripten SDK, `install deno` the pinned deno, `install sde --archive <file>` Intel's CPU emulator, `install vulkan-sdk` the pinned Vulkan SDK every dev.py run then builds against, `install android-sdk --accept-license` the pinned NDK and SDK tools, `install monado` the simulated headset `dev.py test` then runs shaped-xr's session tests on, `install nsight-graphics --accept-license` NVIDIA's D3D12 and Vulkan profiler, `install shaped-view` the model viewer a double-click opens, `install sgl` SGL's tool outside `build/`, for programs that run it) |
| List presets / targets           | `uv run dev.py list-presets` / `list-targets`                     |
| Pin a compiler version           | `uv run dev.py build --toolset <ver>` (`list-toolsets` shows them) |
| Review a PR, a branch or a design | `uv run review.py init <name> --range A..B --goal <goal>` ([readme](tools/review/readme.md); the `reviewing-a-pr` skill drives it) |
| Run an example inside a review    | `uv run review.py run <name>` — executes its `example` blocks against the `run_prefixes` whitelist |
| Find a review's entry files       | `uv run review.py edit <name> [entry]` — every entry and its path, or one path; refuses an ambiguous selector |
| Coding standards & conventions   | [docs/coding-guidelines.md](docs/coding-guidelines.md)           |
| Log or profile something         | [logging](libs/base/clean-core/docs/logging.md) / [profiling](libs/base/clean-core/docs/profiling.md) (`CC_LOG_*`, `CC_RECORD_SCOPE`, `CC_RECORD_STAT`) |
| Recall a library's API fast      | its `cheat-sheet.md` (e.g. [clean-core](libs/base/clean-core/cheat-sheet.md), [nexus](libs/base/nexus/cheat-sheet.md)) |
| Write a test (nexus)             | [cheat-sheet](libs/base/nexus/cheat-sheet.md), then the [docs hub](libs/base/nexus/docs/_index.md) for invocables, fuzzing and the CLI layer |
| Explore the repo                 | `repo_tools` MCP (`repo_search` / `repo_structure`)              |
| All docs                         | [docs/_index.md](docs/_index.md)                                 |

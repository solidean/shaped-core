# Glossary

The words a fresh reader of shaped-core would not know, one line each, with the doc that owns the concept where there is one.
A term is written `- **name, other name**: definition`, which is the shape tools that read this file expect.
A word missing here goes in the first time somebody stumbles on it.

## The repo and its workflow

- **shaped-core**: Shaped Code's foundational C++23 libraries, behind SOLIDEAN, internal tools, customer projects and research; see [libraries.md](libraries.md).
- **SOLIDEAN**: a Shaped Code product, one of the tools these libraries are built for first, which is why a tradeoff here favors our own workloads ([philosophy.md](philosophy.md)).
- **dev.py**: the one build, test, lint and check driver, run as `uv run dev.py <command>`; [guides/building-and-testing.md](guides/building-and-testing.md) is its reference.
- **preset**: a CMake configure preset (`relwithdebinfo-clang`, `release-clang`, …); `--preset` goes after the `dev.py` subcommand.
- **run-logs**: `build/<preset>/run-logs/`, where `dev.py` captures each step's full output while printing one line per step.
- **check, `check --fix`**: the pre-push gate: clang-tidy gates, shaped-linter, clang-format, cross-references, then the tests a change can reach.
- **gate**: one named step of `dev.py check`; a gate runs only when a path it watches changed.
- **ship, `dev.py ship`**: the check, the pull and the push as one command, the way a piece of work ends.
- **ccs**: the C++ compile server `dev.py` builds and tests through wherever it is installed; `--no-server` turns it off.
- **repo_tools**: the MCP server agents explore the repo and read build and test diagnostics with (`repo_search`, `build_diag`, `test_diag`).
- **shaped-linter**: our own C++ and prose linter, with its own lexer and parser and no LLVM; `dev.py lint shaped` runs it ([readme](../tools/shaped-linter/readme.md)).
- **one point per line**: the prose rule for every comment and `.md` file: a line ends where its point ends ([coding-guidelines.md](coding-guidelines.md#prose-style--one-semantic-point-per-line)).
- **cheat sheet**: a library's `cheat-sheet.md`, every important symbol with a one-line comment ([guides/cheat-sheets.md](guides/cheat-sheets.md)).
- **migration guide**: a `docs/migrate-from-*.md`, mapping a familiar API (the stdlib, GLM, Catch2, Vulkan, HLSL, …) onto ours, one line per name.
- **issue**: a markdown file in any `docs/issues/` folder, driven by `dev.py issues`; a closed one moves under `.closed/` ([guides/issue-tracking.md](guides/issue-tracking.md)).
- **bugs-external**: [bugs-external/](bugs-external/_index.md), standalone repros of driver, runtime and compiler bugs we hit, each linked to its workaround.
- **extern**: `extern/<dep>/`, an external dependency with its pin manifest, fetched or vendored ([guides/dependencies.md](guides/dependencies.md)).
- **companion repository**: an opt-in repo cloned beside the checkout with `dev.py companions init`, such as shader-rosetta.
- **review tool, review.py**: a commit range as a folder of entries, answered in a local page and iterated in rounds ([readme](../tools/review/readme.md)).
- **example**: a `*-example` binary showing what a library feels like to use; nothing runs it automatically, `dev.py example <match>` does ([guides/examples.md](guides/examples.md)).
- **capture**: `dev.py example <match> --capture`, a headless run of a graphical example that writes an image.
- **Tier 1, Tier 2, Tier 3**: platform support levels: CI-tested, supported, planned ([platforms.md](platforms.md)).
- **impl**: the namespace and folder for internals (`cc::impl`, `impl/`), never `detail`.
- **east const**: `T const`, never `const T`, the repo's spelling everywhere.

## Library short names

- **cc** (clean-core): foundational containers, memory, strings, assertions, threading and the recording stream; depends on nothing.
- **nx** (nexus): the test framework, Catch2 v3 CLI-compatible; every `*-test` binary links it, and nothing else does.
- **tg** (typed-geometry): strongly typed math and geometry, where a position and a direction are different types.
- **cnet** (clean-net): networking: TCP, datagrams, TLS, HTTP and WebSocket clients, and a loopback dev server.
- **cimd** (clean-simd): SIMD lane types such as `cimd::f32x8<K>`, templated on the instruction set.
- **babel** (babel-data, babel-serializer): data formats, one namespace in two libraries split by what they depend on.
- **vdoc** (versioned-document, versioned-document-file): versioned, mergeable documents, and their `.vdoc` save file.
- **bcache** (blob-cache): a persistent multi-process cache of expensive derived bytes in one SQLite file.
- **sg** (shaped-graphics): the graphics-API wrapper over dx12, vulkan, webgpu and metal.
- **ssc** (shaped-shader-compiler-dxc, -msl): thin wrappers turning HLSL or MSL into an `sg::compiled_shader`.
- **slib** (shaped-shader-library): shader packages, typed shader symbols and hot reloading.
- **sr** (shaped-rendering): concrete render routines, the Dear ImGui renderer, Slug, reconstruction and the window abstraction.
- **sxr** (shaped-xr): sg rendering in a headset through OpenXR.
- **sanim** (shaped-animation): skeletal animation and skinning on the CPU.
- **SGL, sgl** (shaped-graphics-language): our own shading language and its compiler, linter and language server; `sgl` is also its command-line tool.
- **shan** (shader-analysis): what a shader binary costs, read off the binary, for comparing two modules of one entry point.
- **sv** (shaped-viewer): the path-traced visualization renderer at the top of the graphics stack.
- **shaped-view**: the standalone model viewer built on sv.

## Foundations (clean-core)

- **recording, cc::rec**: the one event stream logging, profiling, stats and tracing all write into, a value type ([docs/systems/recording.md](../libs/base/clean-core/docs/systems/recording.md)).
- **recording domain**: the name a library's records carry, which gates and labels them; every library has one and never prints on its own.
- **.ccrec**: a recording saved to a file, read with clean-core's `ccrec` Python package.
- **source sites, `SC_SOURCE_SITES`**: what a `cc::source_location` keeps; at `OPAQUE` only a code address, which `dev.py test` resolves to `file:line`.
- **`CC_ASSERT`**: the assertion macro, on in `relwithdebinfo-*` and compiled out in `release-*`, so its condition must have no side effect.
- **result, `cc::result<T, E>`**: the value-or-error return of an expected failure; asserts guard what may not happen ([error-handling.md](error-handling.md)).
- **pinned_data, `cc::pinned_data<T>`**: a shared, immovable range whose views keep their owner alive; what zero-copy readers hand out.
- **semantic thread**: a thread of control that may or may not have an OS thread; without one, it is run by whoever blocks or pumps.
- **pump, `cc::thread_pump_all()`**: one cycle of every semantic thread with no OS thread, how an unthreaded build makes progress.
- **threaded actor, `cc::threaded_actor`**: an object owning one thread and a typed mailbox, the sanctioned alternative to a raw thread.
- **`SC_THREADS`**: the whole-build threading switch; off, threaded types keep their API and run on the calling thread.
- **description, snapshot, sampler**: system queries: what cannot change, what is true now, and a rate ([docs/systems/system-info.md](../libs/base/clean-core/docs/systems/system-info.md)).

## Testing (nexus)

- **log rule**: a passing test logs no warning or error it did not declare with `nx::expect_warning` and its kin ([docs/log-rule.md](../libs/base/nexus/docs/log-rule.md)).
- **invocable test**: a parametrized test, run once per argument set.
- **bucket**: the class a test lives in (`normal`, `manual`, `pgo_benchmark`, `benchmark`, `example`); only `normal` runs by default.
- **thorough, smoke, `nx::is_thorough()`, `nx::is_smoke()`**: how an expensive test narrows itself for the default run, and further for every preset but the default.
- **PGO benchmark**: a `PGO_BENCHMARK`, a few stable tracked points for profile-guided optimization rather than a benchmarking framework ([guides/perf-results.md](guides/perf-results.md)).

## Geometry and SIMD

- **pos, vec, comp, bivec**: a point, a direction, a bare component tuple and an oriented area in tg, each with its own algebra.
- **maximal object**: tg names the solid as the plain type: `aabb3` is the filled box, and its surface is `aabb3_surface`.
- **fixed_int, `tg::fi192`**: a wrapping two's-complement integer of a fixed bit width, for exact geometric predicates.
- **kernel, `K`**: the instruction set a cimd type is compiled for (`scalar`, `sse2`, `avx2`, `avx512`, `neon`, `simd128`); production code stays templated on it.
- **`cimd::local`**: the kernel of the machine the code was built for, written out when code will run nowhere else.
- **`SC_X64_LEVEL`**: the x86-64 feature level every function may assume (`v3` by default); anything above it is a dispatched cimd kernel.

## Data

- **native structure, aggregator**: babel's two layers: a format parsed as stored, and an opinionated "load an image" or "load a mesh" on top.
- **op, op DAG**: vdoc's source of truth: an immutable, content-addressed graph of edits that the document is materialized from.
- **entity, component, property**: what a vdoc document holds; vdoc ships no components, they are the application's.
- **canonical codec**: vdoc's binary encoding of property values, where two equal values are equal bytes.
- **snapshot (vdoc)**: a materialized document cached against the op it was computed at.
- **layer stack, `vdoc::layer_stack`**: histories stacked into one document, a higher layer winning per property ([layering.md](../libs/data/versioned-document/docs/concepts/layering.md)).
- **workspace**: the disposable UI state stored inside a `.vdoc` file beside its history.
- **singleflight**: blob-cache running one acquire per key at a time, so concurrent callers share one computation.

## Graphics

- **backend**: one graphics API's implementation of sg, a static library of its own: dx12, vulkan, webgpu, metal.
- **smurf naming**: backend types repeat their backend in the name and the namespace (`sg::backend::dx12::dx12_buffer`), so each backend greps apart.
- **handle**: how sg hands out a resource: shared and immutable, `xyz_handle`.
- **epoch**: sg's frame and its fence value; a freed resource is released once its epoch is no longer in flight, and `advance_epoch` never waits.
- **render routine, `sg::render_routine`**: a reusable GPU job registered per context in `ctx.routines`; concrete ones live in sr.
- **emulated**: a feature sg provides in software where the API lacks it, as ray queries on webgpu; `ctx.implementation_of` reports it.
- **Agility SDK**: Microsoft's redistributable D3D12 runtime, used where it was fetched; `SG_HAS_AGILITY` says whether it was, `SC_DX12_RUNTIME` overrides.
- **Slug**: shapes and text drawn on the GPU from their outlines, in sr and SGL module `slug` ([docs/slug.md](../libs/graphics/shaped-rendering/docs/slug.md)).
- **reconstruction**: sr's denoise then upscale step, AMD FSR 3.1 on any GPU, with vendor denoisers such as DLSS where fetched.
- **decal**: a Slug drawing projected onto a scene's surfaces and painted in by sv's tracer.

## Shaders and SGL

- **shader package**: a target's shaders declared with `sc_add_shader_package`, giving typed C++ symbols and hot reloading ([shaders.md](../libs/graphics/shaped-graphics/docs/shaders.md)).
- **acquire, `acquire(ctx)`**: getting a shader's bytecode in the format the given context accepts.
- **compiler edge**: a compiler registered with slib, such as `slib::create_sgl_compiler(inner)` in front of DXC, WGSL or metal.
- **frozen shaders, `SC_FROZEN_SHADERS`**: the shipping mode: no shader file read, no hot reload, recorded bytecode embedded.
- **module (SGL)**: a set of `.sgl` files declaring `module name`, reached by `use name` and always written `name.member`.
- **sum type, case**: an SGL `struct` with `case` variants, told apart by a tag or by `@when`, narrowed with `is`.
- **corpus test**: a language rule tested as an SGL `test` in a file under `tests/corpus/`, run by `dev.py run sgl -- test <file>`.
- **unsupported-yet**: SGL's one diagnostic for language it does not carry yet, given rather than a guess.
- **native route**: SGL writing DXIL or SPIR-V itself, instead of emitting shader text for DXC to compile.
- **polyfill**: a feature SGL emulates on a target lacking it, as ray tracing on webgpu ([raytracing-polyfill.md](../libs/graphics/shaped-graphics-language/docs/raytracing-polyfill.md)).
- **shader diagnostics**: a shader's `print` and `assert`, read back after the epoch and logged, so a failed GPU assert fails a test.

## Graphics words, not ours

The industry's vocabulary, which these docs use without defining it.

- **dx12, D3D12**: Direct3D 12, Microsoft's low-level graphics API on Windows and Xbox.
- **vulkan**: Khronos' cross-platform low-level graphics API, on Windows, Linux and Android.
- **metal**: Apple's graphics API; sg targets Metal 4.
- **webgpu**: the W3C's graphics API for the browser; on wasm, sg reaches it through **emdawnwebgpu**, Emscripten's binding to Google's Dawn implementation.
- **HLSL**: Microsoft's shading language, the one D3D12 consumes and the one most of our older shaders are written in.
- **WGSL**: WebGPU's shading language, consumed as text.
- **MSL**: Metal Shading Language, a C++-based language Apple compiles to a **metallib**, a container of Apple's AIR bytecode.
- **DXC**: the DirectX Shader Compiler, turning HLSL into DXIL, or into SPIR-V for vulkan.
- **DXIL**: D3D12's shader bytecode, an LLVM 3.7 bitcode module inside a DXBC container.
- **SPIR-V**: Vulkan's shader bytecode, a stream of 32-bit words in SSA form.
- **SSA, phi**: static single assignment, the compiler form where every value is written once; a phi picks a value by which branch arrived.
- **PSO, pipeline**: a pipeline state object: shaders and fixed-function state compiled together, expensive to create and so cached.
- **root signature, binding layout**: the declaration of which resources a pipeline's shaders read, and where the host binds them.
- **descriptor, descriptor heap**: a GPU-visible record describing one resource view; a heap is an array of them that shaders index.
- **bindless**: shaders indexing one large descriptor heap rather than binding resources slot by slot per draw.
- **barrier**: a command telling the GPU that a resource changes use, such as from being written to being sampled, so caches and layouts follow.
- **fence**: a GPU-to-CPU synchronization value the GPU signals when it reaches a point in its work.
- **command list, command buffer**: recorded GPU work, submitted to a queue as a unit.
- **swapchain**: the ring of images a window presents from, one shown while the next is drawn.
- **upload, readback**: moving bytes from the CPU into GPU memory, and back out of it after the GPU wrote them.
- **compute shader, workgroup**: a general-purpose GPU program, launched as a grid of workgroups of threads that share fast memory.
- **wave, lane**: the threads a GPU runs in lockstep (a warp on NVIDIA, a wavefront on AMD, a SIMD-group on Apple), and one thread within it.
- **uniform, divergent**: whether a value is the same across a wave; divergent branches make the wave run both sides.
- **acceleration structure, BLAS, TLAS**: ray tracing's search trees: a bottom-level one over a mesh's triangles, a top-level one over placed instances of those.
- **ray query**: ray tracing inline from any shader, which loops over candidate hits itself.
- **ray-tracing pipeline**: ray tracing through separate shader stages the driver schedules: ray generation, closest-hit, any-hit, miss and callables.
- **hit group, any-hit, closest-hit**: the shaders run where a ray meets geometry: any-hit decides whether a candidate counts, closest-hit shades the final one.
- **shader table**: the GPU buffer mapping each instance and ray type to the hit group that runs for it.
- **mip, mipmap**: a texture's chain of half-size copies, sampled at the level that matches its size on screen.
- **anisotropic filtering**: sampling a texture seen at a grazing angle along its stretched footprint, rather than one blurrier mip.
- **BCn, BC1 - BC7**: the block-compressed GPU texture formats, decoded by the GPU in hardware as it samples.
- **reverse-Z**: depth stored from 1 at the near plane to 0 at the far one, which spends float precision where it is needed.
- **view instancing, multiview**: drawing several views, such as a headset's two eyes, in one pass.
- **tonemapping**: mapping high-dynamic-range light values to the range a display shows.
- **denoising, upscaling**: rebuilding a clean image from a noisy path-traced one, and a sharp full-resolution one from a lower resolution.
- **FSR, DLSS**: AMD's and NVIDIA's upscalers; FSR runs on any GPU, DLSS on NVIDIA's alone.
- **OpenXR**: Khronos' API for headsets, through which an application talks to a runtime such as Quest Link or Monado.
- **SDL3**: the cross-platform windowing and input library sr's window abstraction runs on.

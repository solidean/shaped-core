# Requirements

The toolchain shaped-core assumes.
Many of these are *implicit*, encoded in [CMakePresets.json](../CMakePresets.json), the per-library `CMakeLists.txt` and the CMake helper modules rather than stated anywhere.
So they are collected here.
`uv run dev.py doctor` validates the core ones; see the last section.

For *how* to build and test, see
[guides/building-and-testing.md](guides/building-and-testing.md).

## Core toolchain

| Tool       | Minimum            | Why                                                                 |
|------------|--------------------|---------------------------------------------------------------------|
| **CMake**  | 3.28               | See below. The floor lives in the top-level [CMakeLists.txt](../CMakeLists.txt). |
| **Ninja**  | any recent         | The only generator configured by every preset.                      |
| **Python** | 3.10+              | [dev.py](../dev.py) and helper scripts (PEP 723 inline deps). The `extern/*/vendor-*.py` scripts and `fetch-zydis.py` need 3.12, which uv fetches from their header; the other fetch scripts stay at 3.10. |
| **uv**     | any recent         | How every Python entry point is run (`uv run dev.py ...`).           |
| C++ compiler | C++23           | See [Compilers](#compilers). All targets are 64-bit.                |

### Why CMake 3.28

3.28 is the first release with **official C++ named-module support**, on the Ninja and Visual Studio generators.
Keeping it as the floor lets a future module-based library land without bumping the minimum repo-wide.

Nothing in the *current* sources actually needs that much.
The highest feature in use is `target_sources(... FILE_SET TYPE HEADERS)`, which is CMake **3.23**; everything else — the `cxx_std_23` compile feature, presets schema v3 — is satisfied by 3.21.
So 3.28 is a deliberate forward-looking floor, not a present-day necessity.
`dev.py doctor` reads this minimum straight from the top-level `CMakeLists.txt` and checks the installed `cmake` against it, so the two never drift.

## C++ standard

* **C++23**, enforced repo-wide (`CMAKE_CXX_STANDARD 23`, extensions off) and required per-target via the `cxx_std_23` compile feature.
* **64-bit only** — every preset targets x64 / arm64.
* MSVC builds add `/Zc:preprocessor` (conforming preprocessor).

## Compilers

Configured per platform via presets.
"Known-good" means a preset exists and targets it; older versions may work but are untested.

| Platform | Compiler            | Notes                                                        |
|----------|---------------------|-------------------------------------------------------------|
| Windows  | `clang-cl`          | Default (`relwithdebinfo-clang`). The version CI pins is in [guides/ci.md](guides/ci.md#toolchains). |
| Windows  | `cl` (MSVC)         | VS 2022 (toolset 14.44) and VS 2026 (14.52); `*-msvc-*` presets. |
| Linux    | `clang++` / `clang` | Default (`relwithdebinfo-linux-clang`).                      |
| Linux    | `g++` / `gcc`       | `relwithdebinfo-linux-gcc`, the only GCC preset. GCC **13+** for `std::stacktrace`. |
| macOS    | Homebrew `llvm@22`  | Expects `/opt/homebrew/opt/llvm@22/bin/clang++` (arm64). The formula is versioned so a Homebrew bump cannot move the toolchain under us. Targets macOS 26.0; see [below](#macos-deployment-target-and-sdk). |
| Android  | NDK (r29)           | `android-ndk-arm64-*` presets; `uv run dev.py install android-sdk`, or `$ANDROID_NDK_ROOT`. |
| WASM     | Emscripten (emsdk)  | `emscripten-*` presets (single-threaded). See below.        |

**LLVM clang 21 is the floor**, as `clang-cl` and as `clang++`, and dev.py refuses to configure below it, naming the compiler and its version.
Older ones lack C++23 the code uses, and the Visual Studio Build Tools' bundled clang-cl 19 crashes compiling typed-geometry.
Inside the Visual Studio developer environment, dev.py keeps a `clang-cl` already on `PATH` ahead of the Build Tools' own.
Apple clang and Emscripten's clang version themselves apart from LLVM and are not checked; `toolset.CLANG_FLOOR` holds the number.

See [platforms.md](platforms.md) for the full tier matrix — which platforms are actively tested, which are supported, and which are planned.

### macOS: deployment target and SDK

**The `macos-arm-llvm-*` presets set `CMAKE_OSX_DEPLOYMENT_TARGET` to `26.0`**, which puts `-mmacosx-version-min=26.0` on every compile line.
26 is the floor the Metal backend already states, since `sg::create_metal_context` refuses anything older; see its [readme](../libs/graphics/shaped-graphics/backends/metal/readme.md).
Without the pin, Homebrew clang derives its target from the SDK, and picks the SDK for the *running* OS through a per-version config file (`etc/clang/arm64-apple-darwin<N>.cfg`).
That never appears on the command line, so an OS update changed what every TU was compiled for while ninja saw nothing to rebuild.
With the pin, a change to the target is a change to the command line, and that rebuilds everything.

**The SDK is resolved at configure time, not pinned in the presets.**
Pinning one would need an SDK every machine has, and Xcode 27 ships only the 27 SDK while the Command Line Tools 27 still carry the 26 one.
So [MacosSdk.cmake](../tools/cmake/MacosSdk.cmake) asks the compiler which SDK it would use and puts that `-isysroot` on every compile and link line.
That is the config file's newest Command Line Tools SDK, `MacOSX<N>.sdk` for the running OS.
The SDK then moves only when the build directory is reconfigured, and a reconfigure that moves it rebuilds everything.
Without it the config file's `-isysroot` stays off the command line, and objects built against the old SDK are linked silently with TUs compiled against the new one.
`dev.py doctor` warns when a build directory's SDK is no longer the one the compiler would pick.
To build against another SDK, configure with `-DCMAKE_OSX_SYSROOT=<path>`, which the module leaves alone.

Homebrew LLVM 22's libc++ and the macOS 27 SDK need a workaround to build together, which the build applies on its own.
[libcxx-float-h-guard-vs-macos27-math-h](bugs-external/libcxx-float-h-guard-vs-macos27-math-h/readme.md) has why, and when it goes.

### Emscripten / WASM

WebAssembly builds use the [emsdk](https://github.com/emscripten-core/emsdk), which bundles `emcc`, the CMake toolchain file, and its own Node.js — so no separate Node install is needed.
The `wasm-emscripten-*` configure presets reference the toolchain file via `$env{EMSDK}`.

emsdk is a git checkout plus a downloader rather than a package, and `dev.py` installs it:

```bash
uv run dev.py install emsdk                     # into ~/tools/emsdk, at the version tools/emsdk.version pins
uv run dev.py install emsdk --emsdk-path <dir>  # somewhere else, or an existing checkout to update
```

That clones emsdk (or pulls an existing checkout, so it knows the pin), then installs and activates the pinned version with emsdk's own script.
`tools/emsdk.version` is the one pin: CI reads the same file, and `dev.py doctor` says when the emsdk it finds is at another version.
emsdk downloads its own clang, Node.js and Python into the checkout, so it needs nothing from the system beyond `git`.
Activation writes the checkout's own config; it needs neither `--permanent` nor `--system`, because `dev.py` applies the environment to each configure, build and test subprocess itself.

**Do not put emsdk's directories on `PATH`.**
They carry a clang, a node and a python that would shadow the system ones for every other build on the machine.
Nothing needs exporting for an emsdk in `~/tools/emsdk`, the last place `dev.py` looks.
For one elsewhere, set `SC_EMSDK_PATH` or `EMSDK`, or pass `--emsdk-path`.

**On SteamOS** this is the whole story, and it is easier than the rest of the toolchain there.
`/usr` is read-only and replaced wholesale by every OS update, so anything `pacman` installs is temporary and `$HOME` is the only durable place.
emsdk is self-contained under its checkout, and `git` and `python3` are both in the base image.
So it needs no sysroot, no headers and no root, unlike a native clang.

Point `dev.py` at a checkout explicitly with `--emsdk-path`:

```bash
uv run dev.py test --preset emscripten-relwithdebinfo --emsdk-path /path/to/emsdk
```

Resolution order is `--emsdk-path` → the `SC_EMSDK_PATH` env var → an already-activated `EMSDK` → `emcc` on `PATH` → `~/tools/emsdk`.
Tests run under Node by default: `-s NODERAWFS=1` gives the binaries real-filesystem access so the JUnit report is written, and `-s EXIT_RUNTIME=1` propagates the pass/fail exit code.
Deno runs the same artifacts unchanged; `--runtime` picks between them, and [guides/building-and-testing.md](guides/building-and-testing.md#which-runtime-executes-the-artifact) is how.
Threads and WebGPU are both wired, as the `emscripten-threads-*`, `emscripten-webgpu-*` and `emscripten-threads-webgpu-*` presets.
`SC_WASM_EXCEPTIONS=wasm-exceptions` swaps the JS-based exceptions for wasm's own: `-fwasm-exceptions`, setjmp/longjmp on the same mechanism, the proposal's legacy instructions.
It drops the JS `invoke_*` wrapper around every call that may throw, so calls are plain wasm calls and add no JS frames to the engine's stack.
Every object of a link must be built in one mode.

Threads are the repo-wide `SC_THREADS` option rather than a wasm-local knob, and each wasm preset sets it explicitly.
`-pthread` is what predefines `__EMSCRIPTEN_PTHREADS__`, which is what clean-core's `CC_HAS_THREADS` reads, so the flag is the whole of the wiring.
To develop the single-threaded mode natively, use a `singlethreaded-*` preset instead of a wasm build — the knob itself is [platforms.md](platforms.md#threading-sc_threads)'s.

### WebGPU test runtimes

`SC_WASM_WEBGPU=ON` enables Emscripten's emdawnwebgpu port, and the `emscripten-webgpu-*` presets build and pass their suites.
What is missing is an `sg` WebGPU backend, so nothing in the tree opens a device yet — the port is linked and uncalled.
These two runtimes are how that backend gets tested from a CLI once it lands, written down here so a machine can be prepared first.

What they buy is that **WebGPU is reachable from the CLI**, so a wasm graphics build need not be driven through a browser to be tested.
They are also two different implementations of the same spec.
Node's binding is Google's Dawn, which is what Chrome ships; Deno's is wgpu, which is what Firefox ships.
Running both from the CLI therefore covers the quirks of both browser engines, which is the class of bug that otherwise appears only after deploying.

**Deno** has WebGPU built in, with no native module to compile.
`dev.py` installs it, like emsdk:

```bash
uv run dev.py install deno    # into ~/tools/deno, at the version tools/deno.version pins
```

That downloads the release zip, a single self-contained binary, checks it against its published SHA-256, and puts it in `~/tools/deno`.
It needs nothing from the system and writes nothing outside `$HOME`, so it suits SteamOS as it is.
The runtime lookup finds it there ahead of `PATH`, and `dev.py doctor` says when the deno it would launch is at another version.

WebGPU is on by default as of Deno 2.9.6; `--unstable-webgpu` is still accepted but no longer required.
It needs no permission flag either, which is worth knowing because Deno gates most of its capabilities by default: a plain `deno run` on a WebGPU script works.
Deno can also present to a real OS window through `Deno.UnsafeWindowSurface`, which binds a surface to a window handle an FFI windowing library supplies rather than opening one itself.

**Node** gets WebGPU from the `webgpu` package, which ships prebuilt Dawn bindings and needs no build step.

```bash
npm install webgpu
```

Node is the runtime `dev.py test` drives for wasm by default, so it is the shorter path of the two.
A wasm module reaches the binding through `globalThis.navigator.gpu`, which the harness must install before the module loads.

[tools/dev/js/webgpu-preload.mjs](../tools/dev/js/webgpu-preload.mjs) is that install: dev.py loads it with `node --import` ahead of every wasm artifact.
It binds Dawn on the first access to `navigator.gpu`, so an artifact that never asks pays nothing.
Deno carries WebGPU on `navigator` already, so a wasm module finds it with nothing in between.
So sg's WebGPU backend opens a real device under both runtimes, Dawn under node and wgpu under deno, and the GPU tests of `shaped-graphics-test` run on each.
Where the `webgpu` package is not installed, `navigator.gpu` stays undefined and a WebGPU test skips for want of an adapter.

### `std::stacktrace`

clean-core uses `std::stacktrace`, and whether it is usable at all is settled by a **link probe** at configure time.
[DetectStacktraceLib.cmake](../libs/base/clean-core/cmake/DetectStacktraceLib.cmake) is that probe.
It links a probe program rather than asking whether a header exists, which is the only test that distinguishes a declared `std::stacktrace` from an implemented one.
Its verdict picks the link library:

* MSVC / libc++ / newer toolchains — no extra library.
* GCC 14+ libstdc++ — `-lstdc++exp`.
* GCC 13 libstdc++ — `-lstdc++_libbacktrace`.
* A libstdc++ shipped **without** `libstdc++exp` — nothing links, so the stub is configured instead.
  It has `<stacktrace>` and none of its symbols, and SteamOS is where we first hit it; [platforms.md](platforms.md#steamos) has that case.

On the GCC path this makes **GCC 13** the practical floor.
Where `<stacktrace>` is unavailable altogether — notably Emscripten and WASI libc++ — the build does **not** fail either.

The probe also **publishes** its verdict, as clean-core's `PUBLIC` `CC_HAS_STACKTRACE` define, so no consumer can reach a different answer.
[stacktrace.hh](../libs/base/clean-core/src/clean-core/platform/stacktrace.hh) falls back to deciding for itself with `__has_include`, but only when nothing defined it.
That is a build which does not go through our CMake.
Either way an unavailable `<stacktrace>` means an empty `cc::stacktrace` stub (`CC_HAS_STACKTRACE 0`) rather than a compile error.
The configure-time detection downgrades to a status message instead of an error.

### Linkers

On non-MSVC compilers the fastest available linker is auto-selected by [DetectLinker.cmake](../libs/base/clean-core/cmake/DetectLinker.cmake): **mold > lld > system default**.
None are required, and absence just falls back.
MSVC uses its own linker.

## Graphics & windowing

Everything in this section is **optional**, and every piece degrades rather than breaking the build.
That is what makes it worth writing down: a checkout missing all of it configures, builds and passes the whole suite, and the gap only shows up as an example that draws nothing.
`uv run dev.py doctor` reports each line below.

| Need | For | Absent |
|------|-----|--------|
| **Vulkan headers** (`vulkan/vulkan.h`: `uv run dev.py install vulkan-sdk`, an SDK `$VULKAN_SDK` names, or a distro package) | building the vulkan backend at all — `find_package(Vulkan)` gates it | the backend is skipped at configure, and on non-Windows that leaves sg with no backend |
| **Vulkan loader + an ICD** | creating a device at run time | `create_vulkan_context` fails with no graphics device |
| **X11 / XCB / wayland development headers** (Linux) | a *windowed* swapchain, and SDL3 configuring at all | `sr::window_system::try_create` fails and a swapchain reports the platform unsupported; headless present and `--capture` are unaffected |
| **DXC** (`uv run extern/dxc/download-dxc.py`, run by dev.py) | `ssc::dxc`, so a shader package's HLSL becomes DXIL or SPIR-V | every `slib` `acquire` fails, and the examples that draw are gated out of the build |
| **Windows SDK** (`d3d12shader.h`) | DXIL *reflection*, and the dx12 backend | SPIR-V reflection still works, through the vendored SPIRV-Reflect |
| **A dx12 driver reporting shader model 6.8** | running any shader sg compiles, every one being SM 6.8 DXIL | `create_dx12_context` refuses the device, naming the adapter, its driver and the model it reaches |

The Linux windowing entry is headers-only on purpose: SDL loads `libX11` and `libwayland-client` themselves at run time.
So a machine with the runtime and no headers builds a shaped-rendering with `SR_HAS_WINDOW=0`, and never says why at run time.
[platforms.md](platforms.md#steamos) has the one platform where that combination is the default rather than an oversight.

## Developer / IDE tooling

| Tool             | Minimum | Role                                                                   |
|------------------|---------|------------------------------------------------------------------------|
| **clang-format** | **22**  | Authoritative formatter; the [.clang-format](../.clang-format) config uses v22-only option spellings. |
| **clangd**       | 22 fam. | IDE code intelligence; `dev.py doctor` and `dev.py diagnose clangd` use it. clangd 21 crashes on this codebase. |
| clang-tidy       | —       | Advisory only; still being calibrated. Not gating.                     |

The repo's LLVM-based tooling tracks the **22** family.
Pair `clang-format`, `clangd` and — on the clang path — the compiler from the same major version, to avoid format churn and stale diagnostics.

**clang-format is the one you do not have to install.**
`dev.py format` fetches the pinned build into `tools/bin/` when the one it finds is missing or the wrong major, so a toolchain on a different LLVM major is no longer a dead end.
The binary is gitignored rather than committed, and [tools/bin/fetch-clang-format.py](../tools/bin/fetch-clang-format.py) owns the pin.
Run that directly to install ahead of time, or set `SC_SKIP_CLANG_FORMAT_FETCH=1` to keep it off the network.

### diag-launcher

Builds wrap the compiler and linker with [tools/bin/diag-launcher.exe](../tools/bin/diag-launcher.exe), set as `CMAKE_<LANG>_COMPILER_LAUNCHER` / `..._LINKER_LAUNCHER` in the presets.
It captures per-invocation diagnostics into `.diag.json` sidecars that the `repo_tools` `build_diag` MCP tool reads.
It is checked into the repo, so there is no install step.
The `.exe` is Windows-only, so the POSIX presets wire `diag_launcher.sh` → `diag_launcher.py` instead — see [guides/ci.md](guides/ci.md) for which preset gets which.

### Intel SDE

Intel's Software Development Emulator runs a binary as another x86-64 CPU, older or newer than the machine's.
It answers what a binary built at `SC_X64_LEVEL` does on a CPU below it, which no native run can.
Intel asks to accept its license before the download, so the download is yours, and `dev.py` installs the archive you got:

```bash
uv run dev.py install sde                    # names the file and the page to download it from
uv run dev.py install sde --archive <file>   # into ~/tools/sde, checked against the SHA-256 tools/sde.version pins
```

Then `~/tools/sde/sde64 -snb -- <program>` (`sde.exe` on Windows) runs a program as a Sandy Bridge, with AVX but no AVX2, and `-help` lists the CPUs.
There are kits for Windows and Linux x86-64 only.

### Vulkan SDK

LunarG's SDK is what the vulkan backend builds against, and its validation layer is what the vulkan tests run under.

```bash
uv run dev.py install vulkan-sdk   # into ~/tools/vulkan-sdk/<version>, checked against the SHA-256 tools/vulkan-sdk.version pins
```

**Every dev.py run then points `VULKAN_SDK` at it**, so no environment variable is yours to set.
On Linux it also adds the SDK's layers to `VK_ADD_LAYER_PATH`, since an unpacked tarball registers none; the Windows installer registers its own.

### Android SDK

The NDK the Android presets build with, plus what packages and deploys an APK: platform-tools, build-tools and one platform.

```bash
uv run dev.py install android-sdk --accept-license   # into ~/tools/android-sdk, checked against the SHA-1 tools/android-sdk.version pins
```

**The flag is yours to pass**, after reading [Google's license](https://developer.android.com/studio/terms); nothing passes it for you.
**Every dev.py run then points `ANDROID_NDK_ROOT` at it**, unless that is set already.
It needs no Java, since it fetches the archives directly rather than through sdkmanager.
`apksigner`, one of those build-tools, does need a Java runtime, which `feat-android-apk` has yet to settle.

### Nsight Graphics

NVIDIA's profiler for D3D12 and Vulkan: GPU Trace, the shader profiler with per-instruction stall reasons, and frame capture.
Nsight Compute profiles CUDA kernels only, so it cannot see a graphics API's work.

```bash
uv run dev.py install nsight-graphics --accept-license   # into ~/tools/nsight-graphics/<version>, checked against the SHA-256 tools/nsight-graphics.version pins
```

**The flag is yours to pass**, after reading [NVIDIA's license](https://docs.nvidia.com/nsight-graphics/CopyrightAndLicenses/index.html); nothing passes it for you.
The installer is unpacked rather than run, so it needs no admin rights, and `--uninstall` removes the folder.
`host/windows-desktop-nomad-x64/ngfx-ui.exe` in it is the application, and `ngfx.exe` beside it the command line.
**GPU Trace reads the GPU's performance counters**, which NVIDIA's driver keeps for administrators by default.
The NVIDIA Control Panel can allow them to all users ([ERR_NVGPUCTRPERM](https://developer.nvidia.com/ERR_NVGPUCTRPERM)).
Windows x64 only so far.

### Monado

Monado is an OpenXR runtime with a simulated headset, which shaped-xr's session tests run on so that they need no hardware.
Without it they skip.

```bash
uv run dev.py install monado   # builds the commit tools/monado.version pins into ~/tools/monado; Windows only so far
```

It builds from source with its dependencies through vcpkg, and needs the Vulkan SDK and MSVC.
**`dev.py test` then selects it by itself, and nothing else does**: [testing.md](../libs/graphics/shaped-xr/docs/testing.md) says why.
A `VULKAN_SDK` already set wins: an SDK you chose is never replaced by the pinned one.
On Windows the SDK is LunarG's installer, run unattended.
Its core component needs admin rights even when installing into your home, so `dev.py` starts it again elevated and Windows asks you to confirm once.
On Linux it is LunarG's tarball, unpacked, which needs no admin rights.
There are kits for Windows and Linux x86-64 only; macOS builds the metal backend and needs none.

## What `dev.py doctor` validates

```bash
uv run dev.py doctor
```

Checks, in order:

- **cmake** — present, *and* at least the declared minimum
- **ninja**
- a usable **compiler** — the MSVC environment or `clang-cl` on Windows, `clang++` / `g++` elsewhere
- every **compiler** this machine offers beyond that one, advisory: the MSVC toolsets per Visual Studio install, and the clang and gcc found on PATH — what `--preset` and `--toolset` could reach
- that **presets parse**, and that the platform **default preset** exists
- the **coverage** tools, `llvm-cov` and `llvm-profdata`, which coverage and PGO both need
- the **emscripten** toolchain
- the **graphics environment** — Vulkan headers and runtime, windowed-surface support, `sr::window`'s SDL3 backend, and DXC
- the **networking environment** — the vendored TLS backend and its version, whether this platform can enumerate its own trust anchors, a system libcurl, and which HTTP backends this build compiled in
- **clangd** — found, a published `compile_commands.json` present, and a real file parsed cleanly

A red line names the fix.

The networking checks are advisory for the same reason the graphics ones are, and they answer a question no build output does.
`cnet::tls_is_supported()` and `cnet::http_client::level()` are runtime answers, so a build with no TLS still declares `cnet::tls_connect`.
The gap then shows up as an HTTPS request failing for a reason nobody expected.
The `system libcurl` line reports the machine rather than the build, since the backend that would use it is not written yet: it says whether that backend would have anything to bind to.

The graphics checks are advisory too, and for a stronger reason: nothing there can fail a build.
Every graphics library degrades instead of disappearing, so a checkout missing all of it still configures, builds and passes the whole suite.
The first sign of a gap is an example that draws nothing.
The detail line names what a gap costs, since that is the part no other output states.

They run the header probes through the compiler **the selected preset configures**, not a bare `clang++`, so they see the same include path CMake will.
That is the whole answer on a machine whose headers live in a sysroot rather than in `/usr/include`.

The emscripten check is advisory.
With no emsdk signal — `--emsdk-path`, `SC_EMSDK_PATH`, `EMSDK`, or `emcc` on `PATH` — it reports a passing "not configured (optional)" line, so a native-only setup stays green.
Once any signal is present it validates strictly: emsdk located, `emcc` runnable, toolchain file present, and emsdk's `node` reachable.

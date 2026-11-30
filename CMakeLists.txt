# Minimum versions and the rationale: docs/requirements.md
cmake_minimum_required(VERSION 3.28)

# Before project(): the developer environment a build dir keeps, and the .rc rule that goes with it.
# A consuming project includes the same file before its own project(); the file says why.
include("${CMAKE_CURRENT_SOURCE_DIR}/tools/cmake/ConfigureEnvironment.cmake")

# A cross preset names the Unix launcher, and a preset cannot pick one value by host, so a Windows host swaps it here.
if(CMAKE_HOST_WIN32)
    foreach(_launcher CMAKE_C_COMPILER_LAUNCHER CMAKE_CXX_COMPILER_LAUNCHER CMAKE_C_LINKER_LAUNCHER CMAKE_CXX_LINKER_LAUNCHER)
        if("${${_launcher}}" MATCHES "diag_launcher\\.sh$")
            set(${_launcher} "${CMAKE_CURRENT_SOURCE_DIR}/tools/bin/diag-launcher.exe" CACHE STRING "" FORCE)
        endif()
    endforeach()
endif()

project(shaped-core LANGUAGES CXX)

# Lock in C++23 for the whole repo.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# No C++20 modules anywhere in the repo, so the per-TU scan CMP0155 turns on for C++20+ buys nothing.
# It is off repo-wide rather than per preset because that is a fact about our sources, not about a platform.
# Leaving it to the default also makes the build depend on whether a `clang-scan-deps` happens to be on the
# machine: CMake pairs whichever it finds with our compiler, and a scanner cannot read a precompiled header
# another toolchain produced — which is exactly how the Android CI runner broke, having one for its Linux
# clang jobs. Turn this back on with the first `import`, and make sure the scanner matches the compiler.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# Repo-wide build configuration helpers live in tools/cmake/.
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/tools/cmake")

# Every repo-wide flag below goes through sc_build_options(), which also records it on shaped-core::build-config.
# clean-core links that target PUBLIC, so a project consuming shaped-core via add_subdirectory gets the same flags — see the module.
include(BuildConfig)

# Build gating. Both default ON for a top-level build (the normal dev flow) and OFF when
# shaped-core is consumed via add_subdirectory, where a dependent wants the libraries but not
# our test and tool binaries. Must precede add_subdirectory(extern): the tools' externals gate
# on SC_BUILD_TOOLS.
option(SC_BUILD_TESTS "Build the per-library *-test executables" ${PROJECT_IS_TOP_LEVEL})
option(SC_BUILD_TOOLS "Build the developer tools in tools/" ${PROJECT_IS_TOP_LEVEL})
# shaped-linter alone, which `dev.py lint shaped` builds: a consuming project wants it without shaped-core's other tools,
# some of which carry tests of their own that its `dev.py test` would then find.
option(SC_BUILD_LINTER "Build shaped-linter" ${SC_BUILD_TOOLS})
# sgl alone, the compiler every SGL shader package runs at build time: a consuming project that draws needs it, shaped-rendering's own shaders included.
option(SC_BUILD_SGL "Build sgl, which SGL shader packages compile with" ${SC_BUILD_TOOLS})

# Examples are built by every normal and CI build and executed by nobody automatically — building them is
# what keeps them compiling against the API they demonstrate. `dev.py example <match>` runs exactly one.
option(SC_BUILD_EXAMPLES "Build the *-example executables" ${PROJECT_IS_TOP_LEVEL})

# Which libraries this build adds: SC_LIBRARIES names a subset, built with every shaped-core library it depends on, and
# empty is all of them. The table of what each library depends on lives in the module, beside sc_add_library.
# After the three gates above, which decide whether nexus and the libraries' TEST_DEPENDS join a subset.
include(Libraries)

# Which graphics backend the examples are built against.
#
# `auto` takes dx12 where there is one, which on Windows means the vulkan arm is never reached by default — so the
# setting exists to reach it, and building the examples both ways is the only way to see that one shader source
# really does serve both.
#
# Declared here rather than inside an example, and unconditionally: it is repo-wide by name and by description, and
# an example's own early return would make the cache entry appear and disappear with an unrelated feature detection.
# Every graphical example resolves it through sc_resolve_example_backend: a named backend that was not built is a
# configure error, one an example does not support gives a stub target under that example's name, and `auto` takes
# the example's own first choice. See docs/platforms.md.
set(SC_EXAMPLE_BACKEND "auto" CACHE STRING "Backend the graphics examples build against: auto, dx12, vulkan, webgpu or metal")
set_property(CACHE SC_EXAMPLE_BACKEND PROPERTY STRINGS auto dx12 vulkan webgpu metal)

# Build dx12 against the PRE-RELEASE Agility SDK in extern/agility-preview, for DXR's clustered geometry and partitioned TLAS.
# A development switch only: the preview's terms forbid distributing it, so nothing shipped may be built with it ON.
# ON with no preview fetched is a configure error rather than a silent retail build; `dev.py --agility-preview` gives
# it a build directory of its own, since the headers it swaps in rebuild everything that includes d3d12.h.
# See docs/platforms.md.
option(SC_AGILITY_PREVIEW "Build dx12 against the pre-release Agility SDK in extern/agility-preview (development only)" OFF)

# Threading mode for the whole project. OFF reaches the compiler as CC_SINGLE_THREADED, which forces
# clean-core's CC_HAS_THREADS to 0 (see src/clean-core/common/macros.hh); the *-singlethreaded presets set
# it. Forcing single-threaded on a native host is what makes that mode developable without a wasm build.
#
# Neither setting is a wish: a target that cannot honor the value it is given fails configure rather than
# quietly building the other one. ON is refused where there are no threads (Emscripten.cmake), and OFF is
# refused on Apple targets just below. So this is never a lie, whichever way it is set.
#
# No API appears or disappears with it — the threaded types fall back to running on the calling thread (see
# cc::threaded_actor, cc::async_thread_pool). It does change struct layout (node_allocation's slab header),
# so it is a whole-build switch: never set it per-target. Must precede include(Emscripten) below.
option(SC_THREADS "Build with OS thread support; OFF forces a single-threaded build" ON)

# Apple targets cannot honor OFF, so they refuse it instead of building something that is not single-threaded.
#
# Metal reports a command buffer's completion by calling back on a dispatch queue Apple owns, and that thread does not
# go away because this option is off — so an unthreaded Apple build would run sg's completion work on a second thread
# in a build that has compiled its locks out. There is no pollable substitute: MTL4 exposes command-buffer errors
# through that callback and nowhere else.
#
# Keyed on the TARGET rather than the host, which is the whole point: a Mac cross-compiling to wasm is not an Apple
# target, and unthreaded is precisely the mode that build ships in.
if(APPLE AND NOT SC_THREADS)
    message(FATAL_ERROR
        "SC_THREADS=OFF is not supported on Apple targets.\n"
        "The metal backend receives command-buffer completion on a dispatch queue Apple owns, which this option "
        "cannot remove, so a single-threaded Apple build would not actually be single-threaded.\n"
        "To exercise the unthreaded mode on a Mac, build a non-Apple target: the emscripten-* presets are "
        "single-threaded and configure fine from a macOS host.")
endif()

# Back cc::default_memory_resource with mimalloc; OFF uses the global operator new instead.
#
# No API changes with it and no struct layout does either — both are cc::memory_resource implementations behind the
# same pointer, so this is purely which allocator the default resource calls.
# OFF exists because tools cannot see through mimalloc: sanitizers, Valgrind and heap profilers intercept operator new
# and not mi_malloc, so LeakSanitizer never scans mimalloc memory and reports anything owned only by a cc:: container
# as a direct leak. The sanitize-* presets therefore default it OFF.
# Independent of SANITIZE on purpose: sanitizing a mimalloc build stays possible, and is the right configuration when
# what you are chasing is in mimalloc's own behavior.
option(SC_MIMALLOC "Back the default memory resource with mimalloc; OFF uses the global operator new" ON)

# Check typed-geometry's wide-arithmetic claims at runtime: the result width a tg::mul<R> or tg::add<R> names, a shift
# amount, a float converted into a fixed_int.
# These sit in the hottest loops of exact geometry predicates, which is why they are not CC_ASSERTs and default OFF.
# A whole-build switch, never per-target: a header-only check compiled two ways in one program is an ODR violation.
# Off in every preset: a build dir configured with it ON runs the checks now and then, not on every commit.
option(SC_CHECK_WIDE_ARITH "Check typed-geometry's fixed_int width claims and preconditions at runtime" OFF)

# Log a warning wherever a typed-geometry query meets an input it assumes away: parallel lines, a zero-length segment.
# A warning rather than an assert, so a test can feed a special case on purpose and declare it; nexus fails the rest.
# Whole-build for the same ODR reason as SC_CHECK_WIDE_ARITH; the clang debug presets turn it on.
option(SC_CHECK_GEOMETRY_SPECIAL_CASES "Log typed-geometry's geometric special-case assumptions at runtime" OFF)

# Let a context link's releases be watched, so nexus names who still holds a test's context when it reports leftover async work.
# Off, the release path is exactly what it is without the feature; on, every release of a context link pays one load and a compare.
# Whole-build for the same ODR reason as SC_CHECK_WIDE_ARITH: the release is inline.
# Off in every preset, like SC_CHECK_WIDE_ARITH.
option(SC_ASYNC_AMBIENT_TRACE "Let nexus name who holds a test's context when it reports leftover async work" OFF)

# Test clean-simd at every lane width it generates flat, rather than at one 256-bit type per element.
# Every width is every kernel instantiated four times over, which is most of clean-simd-test's compile time.
# Only the test binary sees it, so unlike the checks above it is no ODR hazard; the clang debug presets turn it on.
option(SC_SIMD_EXHAUSTIVE_TESTS "Test clean-simd at every lane width, not one per element type" OFF)

# Shaders come from the binary alone: no source directory is mounted over a package's embedded copy, and nothing hot-reloads.
# An executable that calls sc_embed_shader_bundle serves what its recorded bundle holds without compiling it, and compiles
# the rest from the embedded sources at run time.
# A whole-build switch, set by the frozen-* presets; libs/graphics/shaped-shader-library/docs/frozen-shaders.md is the design.
option(SC_FROZEN_SHADERS "Serve shaders from the binary alone: embedded sources and recorded bytecode, no disk, no reload" OFF)

# A shader's print and assert write records the host reads back and logs; off, SGL writes neither and sg binds nothing for them.
# Its own switch, whose default follows SC_FROZEN_SHADERS: a dev build has them, a shipping one does not.
# libs/graphics/shaped-graphics-language/docs/issues/feat-sgl-gpu-print-and-assert.md is the design.
if(SC_FROZEN_SHADERS)
    set(_sc_shader_diagnostics_default OFF)
else()
    set(_sc_shader_diagnostics_default ON)
endif()
option(SC_SHADER_DIAGNOSTICS "Shaders write print and assert records, which sg reads back and logs" ${_sc_shader_diagnostics_default})

# What an SGL shader does where an operation of it has no value, an integer division by zero or an array index outside
# the array: NONE leaves it the target's undefined behaviour, ABORT ends the invocation, and REPORT logs it as a failed
# assert first, which needs SC_SHADER_DIAGNOSTICS and is ABORT without it.
# DEFINE gives the operation a value instead, a substitute operand's, and the invocation goes on.
# libs/graphics/shaped-graphics-language/docs/spec/semantics/legalization.md LEGAL-65 is the rule.
set(SC_SHADER_UNDEFINED "NONE" CACHE STRING "What an SGL shader does at an operation with no value: NONE, ABORT, REPORT or DEFINE")
set_property(CACHE SC_SHADER_UNDEFINED PROPERTY STRINGS NONE ABORT REPORT DEFINE)
if(NOT SC_SHADER_UNDEFINED MATCHES "^(NONE|ABORT|REPORT|DEFINE)$")
    message(FATAL_ERROR "SC_SHADER_UNDEFINED is NONE, ABORT, REPORT or DEFINE, not '${SC_SHADER_UNDEFINED}'")
endif()

# Keep a frame pointer in every frame, so cc::capture_stack can walk the chain by chasing it — a few nanoseconds a
# frame, against a microsecond for the table-driven unwind that is the only alternative.
#
# Costs roughly 0.5-2% and one register on x86-64, and next to nothing on arm64 where macOS mandates the chain anyway.
# Only clang and GCC honour it: MSVC cannot maintain a frame pointer on x64 at all (/Oy is x86-only), which is why
# Windows walks with RtlCaptureStackBackTrace instead and does not care about this switch.
option(SC_FRAME_POINTERS "Keep frame pointers, so stacks can be captured by chasing the chain" ON)
if (SC_FRAME_POINTERS)
    if (CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND MSVC)
        sc_build_options(COMPILE /Oy-) # clang-cl spells it the MSVC way and rejects -fno-omit-frame-pointer
    elseif (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        sc_build_options(COMPILE -fno-omit-frame-pointer)
    endif()
endif()

# What a binary says about its own source at each cc::source_location: FULL, OPAQUE or OFF → clean-core's CC_SOURCE_SITES.
# FULL keeps file, line and function as strings, as std::source_location does, and is the default.
# OPAQUE keeps only the site's code address, which the build's debug info resolves offline, so a shipped binary names
# no source file and no function; checks drop their condition text too.
# OFF keeps nothing.
# A whole-build switch, never per-target: cc::source_location's layout changes with it.
set(SC_SOURCE_SITES "FULL" CACHE STRING "What a cc::source_location keeps of its site: FULL, OPAQUE or OFF")
set_property(CACHE SC_SOURCE_SITES PROPERTY STRINGS FULL OPAQUE OFF)
if(NOT SC_SOURCE_SITES MATCHES "^(FULL|OPAQUE|OFF)$")
    message(FATAL_ERROR "SC_SOURCE_SITES must be FULL, OPAQUE or OFF, got '${SC_SOURCE_SITES}'")
endif()

# Target CPU is x86-64.
# tools/cmake/Simd.cmake asks, to decide the x86-64 floor and clean-simd's dispatched kernels.
# So do the instruction-tracer tool and its Zydis decoder, which are x86-64 by construction rather than by omission.
# A plain variable rather than a cached option: it describes the target, it is not a choice.
# Must precede add_subdirectory(extern), which gates the zydis build on it.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^([Aa][Mm][Dd]64|[Xx]86_64)$")
    set(SC_ARCH_X64 ON)
else()
    set(SC_ARCH_X64 OFF)
endif()

# The x86-64 feature level the whole build may assume: v1 (SSE2), v2 (SSE4.2, POPCNT), v3 (AVX2, FMA, F16C, BMI) or
# v4 (AVX-512 F/BW/CD/DQ/VL). A floor, not a ceiling — a binary built at v3 faults on the first AVX2 instruction of a
# v2 machine, wherever that instruction is. Anything above it is clean-simd's dispatched kernels, never this switch.
# v3 by default: every mainstream desktop x86 since Haswell (2013) and Zen 1 (2017) has it.
# Android x86_64 defaults to v2, the most its ABI guarantees. Applied by tools/cmake/Simd.cmake; see docs/platforms.md.
# v2-avx is v2 plus AVX without AVX2, FMA or BMI: the level of a consumer built for AVX alone (MSVC's /arch:AVX).
# v3-adx is v3 plus ADX (ADCX, ADOX): Broadwell (2014) and Zen 1 (2017) on, for multi-word arithmetic with two carry chains.
if(ANDROID)
    set(_sc_x64_level_default v2)
else()
    set(_sc_x64_level_default v3)
endif()
set(SC_X64_LEVEL "${_sc_x64_level_default}" CACHE STRING "x86-64 feature level every function may assume: v1, v2, v2-avx, v3, v3-adx or v4")
set_property(CACHE SC_X64_LEVEL PROPERTY STRINGS v1 v2 v2-avx v3 v3-adx v4)

# The clean-simd kernels compiled for runtime dispatch on top of that floor: `auto` (every x86-64 kernel above it, up
# to avx512), a list such as `avx2;avx512`, or empty for none. Only kernels above the floor belong here — the ones at or
# below it are instantiated in the dispatching target itself. See libs/base/clean-simd/src/clean-simd/dispatch.hh.
set(SC_SIMD_KERNELS "auto" CACHE STRING "clean-simd kernels above SC_X64_LEVEL compiled for dispatch: auto, a list, or empty")


# Apply repo-wide build configuration before add_subdirectory so every target is
# instrumented. Each is a no-op unless its driving option/preset is active.
include(Coverage)     # SC_COVERAGE  — LLVM source-based test coverage
include(Sanitizers)   # SANITIZE     — ASan/UBSan wiring (clang only)
include(PGO)          # SC_PGO_*     — IR-based profile-guided optimization (clang only)
include(Emscripten)   # EMSCRIPTEN   — WASM feature + exception-mode knobs
include(Simd)         # SC_X64_LEVEL — the x86-64 feature level every function may assume
include(FloatingPoint) # no floating-point contraction, on every compiler
include(LibcxxFloatH)  # Homebrew LLVM < 23 on Apple: libc++'s <float.h> against the macOS 27 SDK
include(MacosSdk)      # macOS: the SDK on the command line, so it moves only with a reconfigure

# Staging an executable's DLLs beside it on Windows (sc_stage_runtime_dlls), which the example and shader-package
# helpers below both call.
include(RuntimeDlls)
include(SourceFingerprint) # sc_add_source_fingerprint — a cache key that moves with a library's own sources
include(SourcePaths)       # sc_target_source_paths — a source-tree directory as a path relative to the source root
include(Install)           # SC_INSTALL — install() rules and the shaped-core CMake package, set up once the libraries exist

# RelWithDebInfo = Release codegen + assertions + debug info. MSVC/clang-cl default this config to /Ob1
# (inline only functions explicitly marked inline) — a misleading dev default: /O2 is otherwise identical to
# Release, but the inlining downgrade alone leaves heavily-inlined code several times slower (e.g. xxHash's
# short-key hash path was ~5-11x slower under /Ob1). Promote to /Ob2 so RelWithDebInfo matches Release's
# inlining; /Zi debug info and our CC_ASSERTs are untouched. Applied to every target (C and C++) defined below.
if (MSVC)
    sc_build_options(COMPILE $<$<CONFIG:RelWithDebInfo>:/Ob2>)
endif()

# cl.exe writes the COFF object format, capped at 65279 sections, until /bigobj lifts the cap: SGL's larger sources pass
# it in Debug (C1128). clang-cl switches to the big format by itself and takes the flag as it is.
if (MSVC)
    sc_build_options(COMPILE /bigobj)
endif()

# Release on Windows carries debug info on the side: a PDB beside each binary, never inside it, so a release crash symbolizes.
# /OPT:REF and /OPT:ICF restore what /DEBUG turns off, so the code is Release's own.
# Not elsewhere: -g puts the debug info into the binary, which a consumer shipping it would have to split off first.
if (MSVC)
    sc_build_options(COMPILE $<$<CONFIG:Release>:/Z7> LINK $<$<CONFIG:Release>:/DEBUG> $<$<CONFIG:Release>:/OPT:REF>
                     $<$<CONFIG:Release>:/OPT:ICF>)
endif()

# Vendored third-party dependencies (mimalloc, xxHash, ...). Defined before the
# libs so their targets exist when clean-core links them.
add_subdirectory(extern)

# Whether a shader compiler is available: shaped-shader-compiler-dxc links DXC, which is Windows-only and
# present only once extern/dxc has fetched it (adding the `dxc` target). Computed once, here, because
# libraries added *before* the compiler need it too — shaped-graphics' test declares a shader package, and
# an `if(TARGET ...)` there would be false no matter the real answer. A plain variable, not a cached
# option: like SC_ARCH_X64 it describes the environment, it is not a choice.
# DXC is fetched on both platforms and ssc::dxc compiles on both, so the compiler exists wherever the target does.
# Which bytecode it can emit still differs: DXIL reflection needs the Windows SDK's d3d12shader.h, and SPIR-V
# reflection reads the emitted module through the vendored SPIRV-Reflect. The consumer picks by asking a context what
# it accepts, so neither is a build-time choice.
if(TARGET dxc)
    set(SC_HAS_DXC_COMPILER ON)
else()
    set(SC_HAS_DXC_COMPILER OFF)
endif()

# Whether the metal shader compiler is available, on the same terms and for the same reason.
# shaped-shader-compiler-msl is built on every Apple target and gates on nothing else: it links no compiler, resolves
# `xcrun metal` at run time, and emits MSL source where there is no toolchain — so APPLE is the whole answer.
# The metal backend's test declares an SGL package and is added before the compiler, which is what makes this a
# variable rather than an `if(TARGET ...)` down there.
if(APPLE)
    set(SC_HAS_METAL_COMPILER ON)
else()
    set(SC_HAS_METAL_COMPILER OFF)
endif()

# A project that adds shaped-core as a subdirectory reads both too, to gate what compiles shaders (docs/guides/starting-a-project.md).
# Plain variables stop at this directory, so they are handed up; a top-level build has no parent to hand them to.
get_directory_property(_sc_parent_directory PARENT_DIRECTORY)
if(_sc_parent_directory)
    set(SC_HAS_DXC_COMPILER ${SC_HAS_DXC_COMPILER} PARENT_SCOPE)
    set(SC_HAS_METAL_COMPILER ${SC_HAS_METAL_COMPILER} PARENT_SCOPE)
endif()

# Whether a window backend is available.
# shaped-rendering's sr::window is backed by SDL3, present only once extern/sdl3 has fetched it.
# Computed here for symmetry with SC_HAS_DXC_COMPILER.
# Also because an `if(TARGET ...)` down in the library would read as a local choice, when it is a fact
# about the environment.
# A plain variable, not a cached option.
if(TARGET SDL3::SDL3)
    set(SC_HAS_SDL3 ON)
else()
    set(SC_HAS_SDL3 OFF)
endif()

# Browser test-runner helper (sc_add_nexus_web_runner). Included before the libs so both clean-core and
# nexus can build an Emscripten `*-web.html` runner; a no-op on native toolchains.
include(libs/base/nexus/cmake/NexusWebRunner.cmake)

# Example helper (sc_add_example / sc_add_single_file_examples). Included before the libs so each can add
# its own examples/ subdirectory; a no-op when SC_BUILD_EXAMPLES is off.
include(libs/base/nexus/cmake/NexusBinaries.cmake)
include(libs/base/nexus/cmake/Examples.cmake)

# Shader-package helper (sc_add_shader_package). Included before the libs so any of them — including a
# library whose *test* declares a package, like shaped-graphics — can call it.
include(libs/graphics/shaped-shader-library/cmake/ShaderPackage.cmake)

# clean-core must come first: everything depends on it.
sc_add_library(clean-core)
sc_add_library(typed-geometry)

# clean-net (cnet): sockets, HTTP and a loopback dev server, over clean-core alone.
# Above clean-core rather than inside it: a TLS stack and its system libraries are a tax every binary in the repo
# would otherwise pay, and a library that can be left out expresses "absent on this platform" with a target instead
# of a maze of stubs.
sc_add_library(clean-net)

# clean-simd (cimd): fixed-width SIMD lane types templated on a kernel, over clean-core alone.
# Above clean-core so its generated headers and intrinsics includes are paid only by what uses SIMD.
sc_add_library(clean-simd)

# data stack: babel-data + babel-serializer (both namespace babel) for the format codecs, then versioned-document (vdoc) -> versioned-document-file,
# plus blob-cache (bcache) beside them.
# Added in dependency order, the two babel libraries first because both persisting libraries store through babel::sqlite.
# The model library itself depends on clean-core alone, so an in-memory document never links a database engine.
sc_add_library(babel-data)
sc_add_library(babel-serializer)
sc_add_library(versioned-document)
sc_add_library(versioned-document-file)
sc_add_library(blob-cache)

# graphics stack: shaped-graphics (sg) -> shaped-rendering (sr) -> shaped-viewer (sv).
# Added in dependency order; sg pulls in its per-backend static libraries itself.
sc_add_library(shaped-graphics)
sc_add_library(shaped-rendering)
sc_add_library(shaped-xr)
sc_add_library(shaped-viewer)

# shaped-animation (sanim): skeletons, clips, poses and CPU skinning, over typed-geometry and babel's glTF reader.
sc_add_library(shaped-animation)

# shaped-graphics-language (sgl): the SGL compiler, linter and language server. The syntactic half is over clean-core
# alone, so it sits beside the graphics stack rather than on it.
sc_add_library(shaped-graphics-language)

# shader-analysis (shan): what a SPIR-V or DXIL module costs, over babel-data's readers alone.
sc_add_library(shader-analysis)

# shaped-shader-compiler-dxc (ssc): HLSL -> sg::compiled_shader via DXC. Windows-only, and only when
# DXC has been built (extern/dxc adds the `dxc` target). Run `uv run extern/dxc/build-dxc.py` (dev.py
# does this automatically) to enable it.
if(SC_HAS_DXC_COMPILER)
    sc_add_library(shaped-shader-compiler-dxc)
endif()

# shaped-shader-compiler-msl (ssc::msl): MSL -> sg::compiled_shader, for the metal backend.
# APPLE alone gates it: nothing here links a compiler, `xcrun metal` is resolved at run time, and the
# MSL-source arm works on a Mac with no Metal toolchain installed at all.
if(APPLE)
    sc_add_library(shaped-shader-compiler-msl)
endif()

# shaped-shader-library (slib): shader packages + hot reload, over sg. Added after ssc so its optional
# dxc compiler adapter can see that target; the packages themselves work without any compiler.
sc_add_library(shaped-shader-library)

# nexus goes LAST among the libraries even though it lives in libs/base: nothing here links it but test binaries, so
# the harness sits on top of everything it tests. It may therefore depend on any library — today babel-data, for the
# JSON sidecars — and the add order is what makes that direction readable.
# A SC_LIBRARIES subset has it only when it builds tests, tools or examples, which is all that links it.
sc_add_library(nexus)

# Developer tools. instruction-tracer needs the Win32 debug API, dbghelp and the fetched Zydis
# decoder (extern/zydis); it gates itself on the `zydis` target existing, so a checkout that has
# not fetched it still configures.
#
# x86-64 only, and not incidentally: it single-steps a debuggee through the x86-64 CONTEXT registers
# (Rip/Rsp/EFlags) and decodes with Zydis, an x86 decoder. Windows on ARM64 has neither, so the tool is
# absent there rather than ported — see SC_ARCH_X64 above.
#
# The repo's own tools and the cross-library examples below belong to no library, so a SC_LIBRARIES subset adds none of them.
if(SC_BUILD_TOOLS AND NOT SC_LIBRARY_SUBSET AND WIN32 AND SC_ARCH_X64 AND TARGET zydis)
    add_subdirectory(tools/instruction-tracer)
endif()

# shaped-linter: a self-contained C++ custom linter (its own lexer + parser, no LLVM). Cross-platform,
# so it gates on SC_BUILD_TOOLS alone; clean-core and nexus are already added above.
# A subset adds it too: it is what `dev.py lint shaped` runs in a consuming project, and SC_BUILD_LINTER puts nexus in every subset.
if(SC_BUILD_TOOLS OR SC_BUILD_LINTER)
    add_subdirectory(tools/shaped-linter)
endif()

# Cross-library examples: the ones that demonstrate several libraries together and so belong to no single
# one. Added last, after every library it may reach, and before sc_finalize_shader_packages() below because
# a graphical example declares its own shader package.
if(SC_BUILD_EXAMPLES AND NOT SC_LIBRARY_SUBSET AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/examples/CMakeLists.txt")
    add_subdirectory(examples)
endif()

# The install rules and the package config for the built libraries, when SC_INSTALL asks for them. See tools/cmake/Install.cmake.
sc_install_libraries()

# The end-of-configure registries: each collects what every target declared, so it runs once all of them exist.
function(sc_finalize_build)
    # Generate the browser test-runner pages once every *-web module has been registered (Emscripten only):
    # one page per library plus the aggregate tests-web.html. See cmake/NexusWebRunner.cmake.
    sc_finalize_web_runners()

    # Which executables are nexus binaries and what they carry, for dev.py. See libs/base/nexus/cmake/NexusBinaries.cmake.
    sc_write_nexus_binary_manifest()

    # Check that every declared shader package found the shaped-shader-library target. See
    # libs/graphics/shaped-shader-library/cmake/ShaderPackage.cmake.
    sc_finalize_shader_packages()

    # Check that tools/cmake/Libraries.cmake's table names every shaped-core library each library links.
    sc_check_library_links()
endfunction()

# As a subdirectory of another project, "every target" includes the consumer's, which do not exist yet here.
# So the finalizers run at the end of the top-level CMakeLists instead, and the consumer's tests and shader packages are seen with ours.
# A consumer calls none of them itself: two writers of nexus-binaries.json would be a generate error.
if(PROJECT_IS_TOP_LEVEL)
    sc_finalize_build()
else()
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL sc_finalize_build)
endif()

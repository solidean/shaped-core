cmake_minimum_required(VERSION 3.28)
project(shaped-graphics LANGUAGES CXX)

# shaped-graphics (sg::) is the backend-agnostic graphics-API core: context / command_list /
# GPU resource types plus the pure-virtual backend bridge. Concrete backends live under
# backends/ as their own static libraries and are added conditionally below.
add_library(shaped-graphics
    src/shaped-graphics/fwd.cc
    src/shaped-graphics/resource/raw_buffer.cc
    src/shaped-graphics/resource/raw_texture.cc
    src/shaped-graphics/bytes_future.cc
    src/shaped-graphics/command_list/command_list.cc
    src/shaped-graphics/command_list/array_access_declaration.cc
    src/shaped-graphics/command_list/upload.cc
    src/shaped-graphics/command_list/download.cc
    src/shaped-graphics/command_list/copy.cc
    src/shaped-graphics/command_list/compute.cc
    src/shaped-graphics/command_list/impl/aliasing_scope.cc
    src/shaped-graphics/command_list/raster.cc
    src/shaped-graphics/command_list/raytracing.cc
    src/shaped-graphics/command_list/query.cc
    src/shaped-graphics/query/gpu_timestamp.cc
    src/shaped-graphics/raytracing/acceleration_structure.cc
    src/shaped-graphics/raytracing/blas_slots.cc
    src/shaped-graphics/raytracing/partitioned_tlas.cc
    src/shaped-graphics/raytracing/impl/hit_record_check.cc
    src/shaped-graphics/raytracing/impl/software_trace.cc
    src/shaped-graphics/barrier/command_list_slot.cc
    src/shaped-graphics/barrier/footprint.cc
    src/shaped-graphics/barrier/array_declarations.cc
    src/shaped-graphics/binding/binding.cc
    src/shaped-graphics/binding/impl/binding_conflicts.cc
    src/shaped-graphics/binding/impl/portability.cc
    src/shaped-graphics/binding/layout_fit.cc
    src/shaped-graphics/binding/binding_group_layout.cc
    src/shaped-graphics/binding/pipeline_layout.cc
    src/shaped-graphics/binding/impl/layout_hash.cc
    src/shaped-graphics/binding/impl/shader_codec.cc
    src/shaped-graphics/compute/compute_pipeline.cc
    src/shaped-graphics/raster/raster_pipeline.cc
    src/shaped-graphics/raytracing/raytracing_pipeline.cc
    src/shaped-graphics/raytracing/raytracing_shader_table.cc
    src/shaped-graphics/binding/binding_group.cc
    src/shaped-graphics/binding/staging_binding_group.cc
    src/shaped-graphics/binding/bindless_array.cc
    src/shaped-graphics/context/pipeline_cache.cc
    src/shaped-graphics/context/cold_caches.cc
    src/shaped-graphics/context/impl/builder_warmup.cc
    src/shaped-graphics/context/native_debug_info.cc
    src/shaped-graphics/context/gpu_selector.cc
    src/shaped-graphics/context/known_issues.cc
    src/shaped-graphics/present/swapchain.cc
    src/shaped-graphics/routine/reload_generation.cc
    src/shaped-graphics/routine/render_routine.cc
    src/shaped-graphics/routine/routine_registry.cc
    src/shaped-graphics/context/context.cc
    src/shaped-graphics/context/impl/completion_waiter.cc
    src/shaped-graphics/context/impl/debug_windows.cc
    src/shaped-graphics/context/impl/device_lifecycle.cc
    src/shaped-graphics/context/impl/forward_waits.cc
    src/shaped-graphics/context/impl/gpu_capture.cc
    src/shaped-graphics/context/gpu_load_sampler.cc
    src/shaped-graphics/context/metrics.cc
    src/shaped-graphics/context/persistent.cc
    src/shaped-graphics/context/transient.cc
    src/shaped-graphics/context/upload.cc
    src/shaped-graphics/context/download.cc
    src/shaped-graphics/context/uncached.cc
    src/shaped-graphics/context/cached.cc
    src/shaped-graphics/memory/memory_heap.cc
    src/shaped-graphics/resource/impl/texture_copy_region.cc
    src/shaped-graphics/transfer/impl/transfer_scheduler.cc
    src/shaped-graphics/transfer/stream.cc
    src/shaped-graphics/transfer/stream_handle.cc
    src/shaped-graphics/transfer/stream_source.cc
)

# Public headers live co-located in src/. FILE_SET models the public API explicitly.
target_sources(shaped-graphics
    PUBLIC
    FILE_SET public_headers
    TYPE HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
    FILES
    src/shaped-graphics/fwd.hh
    src/shaped-graphics/all.hh
    src/shaped-graphics/types.hh
    src/shaped-graphics/exceptions.hh
    src/shaped-graphics/context/context.hh
    src/shaped-graphics/context/impl/completion_waiter.hh
    src/shaped-graphics/context/impl/debug_windows.hh
    src/shaped-graphics/context/impl/device_lifecycle.hh
    src/shaped-graphics/context/impl/forward_waits.hh
    src/shaped-graphics/context/impl/gpu_capture.hh
    src/shaped-graphics/context/persistent.hh
    src/shaped-graphics/context/transient.hh
    src/shaped-graphics/context/upload.hh
    src/shaped-graphics/context/download.hh
    src/shaped-graphics/context/uncached.hh
    src/shaped-graphics/context/cached.hh
    src/shaped-graphics/context/capabilities.hh
    src/shaped-graphics/transfer/stream.hh
    src/shaped-graphics/transfer/stream_handle.hh
    src/shaped-graphics/transfer/stream_sink.hh
    src/shaped-graphics/transfer/stream_source.hh
    src/shaped-graphics/routine/reload_generation.hh
    src/shaped-graphics/routine/render_routine.hh
    src/shaped-graphics/routine/render_routine_base.hh
    src/shaped-graphics/routine/routine_params.hh
    src/shaped-graphics/routine/routine_registry.hh
    src/shaped-graphics/context/pipeline_cache.hh
    src/shaped-graphics/command_list/command_list.hh
    src/shaped-graphics/command_list/array_access_declaration.hh
    src/shaped-graphics/command_list/impl/aliasing_scope.hh
    src/shaped-graphics/command_list/upload.hh
    src/shaped-graphics/command_list/download.hh
    src/shaped-graphics/command_list/copy.hh
    src/shaped-graphics/command_list/compute.hh
    src/shaped-graphics/command_list/raster.hh
    src/shaped-graphics/command_list/raytracing.hh
    src/shaped-graphics/command_list/query.hh
    src/shaped-graphics/query/gpu_timestamp.hh
    src/shaped-graphics/query/driver_statistic.hh
    src/shaped-graphics/raytracing/acceleration_structure.hh
    src/shaped-graphics/raytracing/blas_slots.hh
    src/shaped-graphics/raytracing/impl/hit_record_check.hh
    src/shaped-graphics/raytracing/impl/software_trace.hh
    src/shaped-graphics/resource/raw_buffer.hh
    src/shaped-graphics/resource/buffer.hh
    src/shaped-graphics/resource/rebar_buffer.hh
    src/shaped-graphics/resource/pixel_format.hh
    src/shaped-graphics/raster/primitive_topology.hh
    src/shaped-graphics/raster/rasterization_state.hh
    src/shaped-graphics/raster/blend_state.hh
    src/shaped-graphics/raster/depth_stencil_state.hh
    src/shaped-graphics/raster/vertex_input.hh
    src/shaped-graphics/resource/vertex_buffer_view.hh
    src/shaped-graphics/resource/index_buffer_view.hh
    src/shaped-graphics/raster/raster_pipeline.hh
    src/shaped-graphics/resource/raw_texture.hh
    src/shaped-graphics/resource/texture.hh
    src/shaped-graphics/resource/texture_traits.hh
    src/shaped-graphics/resource/texture_descriptions.hh
    src/shaped-graphics/binding/sampler.hh
    src/shaped-graphics/resource/texture_region.hh
    src/shaped-graphics/barrier/command_list_slot.hh
    src/shaped-graphics/barrier/resource_access.hh
    src/shaped-graphics/barrier/resource_access_state.hh
    src/shaped-graphics/barrier/access_inference.hh
    src/shaped-graphics/barrier/footprint.hh
    src/shaped-graphics/barrier/transfer_pin.hh
    src/shaped-graphics/barrier/array_declarations.hh
    src/shaped-graphics/resource/subresource.hh
    src/shaped-graphics/barrier/subresource_state.hh
    src/shaped-graphics/resource/views.hh
    src/shaped-graphics/binding/binding.hh
    src/shaped-graphics/binding/binding_group_layout.hh
    src/shaped-graphics/binding/pipeline_layout.hh
    src/shaped-graphics/context/adapter_info.hh
    src/shaped-graphics/context/known_issues.hh
    src/shaped-graphics/context/gpu_metrics.hh
    src/shaped-graphics/context/metrics.hh
    src/shaped-graphics/binding/compiled_shader.hh
    src/shaped-graphics/binding/shader_stage.hh
    src/shaped-graphics/compute/compute_pipeline.hh
    src/shaped-graphics/raytracing/raytracing_pipeline.hh
    src/shaped-graphics/raytracing/raytracing_shader_table.hh
    src/shaped-graphics/binding/binding_group.hh
    src/shaped-graphics/binding/staging_binding_group.hh
    src/shaped-graphics/binding/bindless_array.hh
    src/shaped-graphics/binding/impl/bindless_array_state.hh
    src/shaped-graphics/present/swapchain.hh
    src/shaped-graphics/bytes_future.hh
    src/shaped-graphics/memory/allocation_info.hh
    src/shaped-graphics/memory/memory_heap.hh
)

target_compile_features(shaped-graphics PUBLIC cxx_std_23)

# Expose "src" so '#include <shaped-graphics/...>' works for consumers.
target_include_directories(shaped-graphics
    PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
)

# clean-core provides the vocabulary types + assertions; typed-geometry the math types sg's
# resource/viewport/geometry APIs will speak in.
# blob-cache is PUBLIC because pipeline_cache's persistence seam names bcache::blob_cache in a public header.
# It links babel/SQLite privately, so the cost here is one forward-declared type, not the storage engine.
target_link_libraries(shaped-graphics PUBLIC clean-core typed-geometry blob-cache)

# SC_SHADER_DIAGNOSTICS is the root CMakeLists' switch; an add_subdirectory consumer that never set it follows its frozen state.
if(NOT DEFINED SC_SHADER_DIAGNOSTICS)
    if(SC_FROZEN_SHADERS)
        set(SC_SHADER_DIAGNOSTICS OFF)
    else()
        set(SC_SHADER_DIAGNOSTICS ON)
    endif()
endif()
# Public: a backend binds the debug window by it, and slib asks SGL for records by it.
target_compile_definitions(shaped-graphics PUBLIC SG_SHADER_DIAGNOSTICS=$<BOOL:${SC_SHADER_DIAGNOSTICS}>)

# Enable conforming preprocessor for MSVC
target_compile_options(shaped-graphics
    PUBLIC
    $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>
)

# Backends: each is its own static library that links this core. A backend is built only where it is
# available for the platform/build: dx12 needs Windows (its SDK ships with it), vulkan needs the
# Vulkan SDK on a non-web target. Enabled backends are collected so the test binary link-checks them.
#
# _sg_test_drivers is the narrower list: the backends that also register an entry-point driver in the API test
# binary. It is not the same question as "does this backend build" — a backend that builds without registering can
# invoke nothing, so it must not switch the cross-backend API tests on.
#
# A backend still being built out registers but disables its driver, which is what makes its two test flags do
# different jobs: registering builds the per-invocable aliases, so one API test runs against it by being named
# exactly, while nx::config::disabled keeps a full sweep out of the seams that still abort.
# Both backends are past that now and both sweep. See tests/backends/vulkan-entry.cc.
set(_sg_backends "")
set(_sg_test_drivers "")

# The sc_nexus_binary arguments every test binary with a dx12 WARP driver passes, empty where there is no WARP.
# On a GPU-less host WARP runs the whole GPU sweep, and it compiles each shader single-threaded on first use, which is
# tens of seconds on a small CI runner rather than milliseconds on a GPU; the binaries that bring it up get the time it takes.
# Cached, so the libraries above sg that carry a WARP driver of their own see it too.
if(WIN32)
    set(SG_WARP_TEST_BINARY_ARGS TIMEOUT 180 CACHE INTERNAL "")
else()
    set(SG_WARP_TEST_BINARY_ARGS "" CACHE INTERNAL "")
endif()

# Registers a test binary that carries a dx12 WARP driver: the timeout above, and the WARP it runs on.
# Windows' own WARP traces some scenes wrong (docs/bugs-external/warp-raytracing-wrong-capture), so where
# `uv run extern/warp/fetch-warp.py` fetched the pinned one, its DLL is staged beside the binary and loaded instead.
# SG_HAS_PINNED_WARP tells the binary's tests which of the two they run on, for a skip that only the system one needs.
# A function is global once defined, so the libraries above sg register theirs through it too.
# TIMEOUT replaces the allowance above, for a binary that needs longer still.
function(sg_warp_test_binary target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "TIMEOUT" "")
    if(arg_TIMEOUT)
        sc_nexus_binary(${target} KINDS tests TIMEOUT ${arg_TIMEOUT})
    else()
        sc_nexus_binary(${target} KINDS tests ${SG_WARP_TEST_BINARY_ARGS})
    endif()
    if(SC_PINNED_WARP_DLL)
        sc_stage_runtime_dlls(${target} TAG ${target}-warp DLLS "${SC_PINNED_WARP_DLL}")
        target_compile_definitions(${target} PRIVATE SG_HAS_PINNED_WARP=1)
    else()
        target_compile_definitions(${target} PRIVATE SG_HAS_PINNED_WARP=0)
        # A WARP staged while one was pinned would still load in place of Windows' own, which SG_HAS_PINNED_WARP=0 denies.
        # The define's flip relinks the binary, so this runs exactly when the pin went away.
        if(WIN32)
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_FILE_DIR:${target}>/d3d10warp.dll" VERBATIM)
        endif()
    endif()
endfunction()

if(WIN32)
    add_subdirectory(backends/dx12)
    list(APPEND _sg_backends shaped-graphics-dx12)
    list(APPEND _sg_test_drivers dx12)
endif()

# APPLE covers macOS and iOS alike. metal-cpp is vendored, so the only thing that can be absent is the platform —
# but the target is gated in extern/CMakeLists.txt, so check for it rather than re-deriving the condition.
if(APPLE AND TARGET metal-cpp)
    add_subdirectory(backends/metal)
    list(APPEND _sg_backends shaped-graphics-metal)
    list(APPEND _sg_test_drivers metal)
endif()

if(NOT EMSCRIPTEN)
    # Optional: the vulkan backend links the loader, so it only builds when the SDK is present.
    find_package(Vulkan)
    if(Vulkan_FOUND)
        add_subdirectory(backends/vulkan)
        list(APPEND _sg_backends shaped-graphics-vulkan)
        list(APPEND _sg_test_drivers vulkan)
    else()
        message(STATUS "shaped-graphics: Vulkan SDK not found, skipping the vulkan backend")
    endif()
endif()

# The WebGPU backend builds over emdawnwebgpu, which only the Emscripten WebGPU presets bring.
if(EMSCRIPTEN AND SC_WASM_WEBGPU)
    add_subdirectory(backends/webgpu)
    list(APPEND _sg_backends shaped-graphics-webgpu)
    list(APPEND _sg_test_drivers webgpu)
endif()

# Test executable. Tests are organized by topic under tests/<topic>/. Pure/abstract-surface tests (value
# types, no GPU) compile unconditionally; the backend-agnostic sg *API* tests are context_handle
# INVOCABLE_TESTs run against every available backend and are gated on a registered driver being present
# (_sg_test_drivers, below), since the nexus orphan check fails an enabled invocable that no driver invokes. Per-backend smoke tests and
# internal invariants live with their backend as their own *-test binary (see backends/dx12/tests).
if(SC_BUILD_TESTS)
    add_executable(shaped-graphics-test
        tests/main.cc
        tests/buffer/views-test.cc
        tests/texture/texture-test.cc
        tests/texture/texture-view-test.cc
        tests/transfer/bytes_future-test.cc
        tests/transfer/stream_handle-test.cc
        tests/transfer/transfer_scheduler-test.cc
        tests/binding/binding-test.cc
        tests/binding/binding_conflicts-test.cc
        tests/binding/layout_hash-test.cc
        tests/binding/portability-test.cc
        tests/binding/slot-table-test.cc
        tests/binding/shader_codec-test.cc
        tests/pipeline/raster_pipeline-test.cc
        tests/sampler/sampler-test.cc
        tests/barrier/access_state-test.cc
        tests/barrier/subresource-test.cc
        tests/barrier/transfer-pin-test.cc
        tests/barrier/slot-test.cc
        tests/barrier/slot-recording-test.cc
        tests/barrier/array-plan-test.cc
        tests/barrier/array-declaration-book-test.cc
        tests/context/stats-recording-test.cc
        tests/raytracing/hit-row-test.cc
    )
    sg_warp_test_binary(shaped-graphics-test)

    # Cross-backend API tests: run the sg API against each backend compiled into this binary. Each backend
    # contributes an entry-point driver under tests/backends/; the alias setup (tests/backends/backends.cc) makes
    # each invocable runnable by name across all backends. Only meaningful when some driver actually registers —
    # a compiled-but-unregistered backend leaves every invocable orphaned (100+ of them), which fails the binary.
    #
    # A CPU / validation backend would make this guard unnecessary, since a driver would always be present.
    # issue: feat-sg-cpu-validation-backend
    if(_sg_test_drivers)
        target_sources(shaped-graphics-test PRIVATE
            tests/backends/backends.cc
            tests/context/context-test.cc
            tests/context/known-issues-test.cc
            tests/context/metrics-test.cc
            tests/context/cold-caches-test.cc
            tests/context/native-debug-info-test.cc
            tests/context/gpu-selector-test.cc
            tests/buffer/buffer-test.cc
            tests/buffer/rebar_buffer-test.cc
            tests/texture/texture-create-test.cc
            tests/texture/texture-feature-test.cc
            tests/command_list/command_list-test.cc
            tests/command_list/debug-marker-test.cc
            tests/command_list/index_buffer_alignment-test.cc
            tests/command_list/parallel-rendering-test.cc
            tests/transfer/transfer-test.cc
            tests/transfer/transfer-fuzz-test.cc
            tests/transfer/upload-async-test.cc
            tests/transfer/download-async-test.cc
            tests/transfer/texture-async-test.cc
            tests/transfer/texture-async-interleave-test.cc
            tests/transfer/overlapping-readback-test.cc
            tests/barrier/concurrent-layout-test.cc
            tests/barrier/cross-list-ordering-test.cc
            tests/barrier/freeze-test.cc
            tests/transfer/stream-test.cc
            tests/copy/buffer-texture-copy-test.cc
            tests/copy/copy-test.cc
            tests/copy/fill-clear-test.cc
            tests/copy/texture-texture-copy-test.cc
            tests/transient/transient-test.cc
            tests/binding/binding-group-array-test.cc
            tests/binding/staging-binding-group-test.cc
            tests/binding/writable-null-test.cc
            tests/binding/bindless-array-test.cc
            tests/barrier/barrier-test.cc
            tests/error-handling/error-handling-test.cc
            tests/raytracing/raytracing-test.cc
            tests/query/query-test.cc
            tests/present/present-test.cc
        )
        if(WIN32)
            target_sources(shaped-graphics-test PRIVATE tests/backends/dx12-entry.cc tests/backends/dx12-agility-process.cc
                                                        tests/backends/dx12-rtv-record-time-test.cc)
        endif()
        if(Vulkan_FOUND)
            target_sources(shaped-graphics-test PRIVATE tests/backends/vulkan-entry.cc
                                                        tests/backends/vulkan-shared-atomics-test.cc
                                                        tests/backends/vulkan-dropped-list-test.cc)
        endif()
        if(WIN32 AND Vulkan_FOUND)
            target_sources(shaped-graphics-test PRIVATE tests/backends/cross-api-forward-waits-test.cc)
        endif()
        if(APPLE AND TARGET metal-cpp)
            target_sources(shaped-graphics-test PRIVATE tests/backends/metal-entry.cc)
            # main() arms Metal's validation layer, which is an environment switch read before the framework
            # initializes — so it cannot be done from the entry driver the way the other backends' config flags are.
            target_compile_definitions(shaped-graphics-test PRIVATE SG_TEST_HAS_METAL)
        endif()
        if(EMSCRIPTEN AND SC_WASM_WEBGPU)
            target_sources(shaped-graphics-test PRIVATE tests/backends/webgpu-entry.cc)
        endif()
    endif()

    target_link_libraries(shaped-graphics-test
        PRIVATE
        shaped-graphics
        ${_sg_backends}
        nexus
    )

    # A shader package declared by a *consumer* of sg. shaped-graphics itself does not depend on the
    # shader library -- the arrow points slib -> sg -- but a target built on sg may declare its own
    # shaders, and this test binary is the proof. slib is defined after us in the root CMakeLists, which
    # is fine: target_link_libraries resolves item names at generate time. Gated on a compiler existing,
    # so the package is worth compiling (slib's own tests cover the mechanism with a fake compiler
    # everywhere); the gate is a variable rather than if(TARGET ...) because slib does not exist yet here.
    if(SC_HAS_DXC_COMPILER AND _sg_backends)
        target_sources(shaped-graphics-test PRIVATE tests/shader_package/shader_package-test.cc)
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_shaders
            NAMESPACE  sg::test::shaders
            SOURCE_DIR tests/shaders/hlsl
            LANGUAGE   hlsl
            SHADERS
                double_values.hlsl:compute:main
                fragment_hazard.hlsl:vertex:vs_main
                fragment_hazard.hlsl:fragment:ps_write
                fragment_hazard.hlsl:fragment:ps_read
                pattern_fill.hlsl:compute:main
                mesh.hlsl:mesh:ms_main
                mesh.hlsl:task:as_main
                mesh.hlsl:mesh:ms_halves
                mesh.hlsl:fragment:ps_main
        )
        # What tests/shaders/shader_fixtures.cc keys on: the SGL package is always there, this one is not.
        target_compile_definitions(shaped-graphics-test PRIVATE SG_TEST_HAS_HLSL_SHADERS=1)

        # The one tier-1 test that executes raster shaders, for the hazard only a running GPU shows.
        target_sources(shaped-graphics-test PRIVATE tests/command_list/fragment-write-hazard-test.cc)

        # The mesh and task stages from HLSL; tests/pipeline/sgl-mesh-test.cc draws SGL's on every backend.
        target_sources(shaped-graphics-test PRIVATE tests/pipeline/mesh-test.cc)

        # The render-routine framework tests are backend-agnostic invocables like the rest of the tier-1
        # suite, so they need only the shader package this block already gated: the end-to-end test
        # registers both DXC compilers and lets the asset pick whichever format the context accepts.
        target_sources(shaped-graphics-test PRIVATE tests/routine/routine-test.cc)

        # The two tests that compare TWO live contexts cannot be invocables -- the harness hands out one --
        # so they create their own, and creating one means naming a backend.
        if(WIN32 AND TARGET shaped-graphics-dx12)
            target_sources(shaped-graphics-test PRIVATE tests/routine/routine-contexts-test.cc)
        endif()
    endif()

    # The same fixture in SGL, and NOT behind the DXC gate: that is the whole point of a uniform language.
    # A WebGPU context needs no external compiler for it, and where DXC exists the same source serves dxil and spirv.
    #
    # shader_fixtures.cc is the one slib::shader_library this binary has, so it lands here rather than in the DXC
    # block above: a build without DXC still has the SGL package to serve.
    if(_sg_backends)
        target_sources(shaped-graphics-test PRIVATE
            tests/shaders/shader_fixtures.cc
            tests/shaders/sgl-package-test.cc
            tests/compute/compute-test.cc
            tests/compute/compute-sync-test.cc
            tests/barrier/sticky-array-test.cc
            tests/compute/compute-coherence-test.cc
            tests/compute/compute-float-specials-test.cc
            tests/compute/compute-affine-memory-test.cc
            tests/compute/compute-constant-buffers-test.cc
            tests/compute/compute-diagnostic-routes-test.cc
            tests/compute/compute-diagnostics-test.cc
            tests/compute/compute-assert-billing-test.cc
            tests/compute/compute-bgra8-test.cc
            tests/compute/compute-norm16-test.cc
            tests/compute/compute-sixteen-bit-test.cc
            tests/compute/compute-sixty-four-bit-test.cc
            tests/compute/compute-double-maths-test.cc
            tests/compute/compute-pack-routes-test.cc
            tests/compute/compute-array-equality-test.cc
            tests/compute/compute-partial-unroll-test.cc
            tests/compute/compute-struct-arrays-test.cc
            tests/compute/compute-native-dxil-test.cc
            tests/compute/compute-native-spirv-test.cc
            tests/compute/compute-matrix-arithmetic-test.cc
            tests/compute/compute-float-atomics-test.cc
            tests/compute/compute-differentiable-buffers-test.cc
            tests/compute/compute-splat-fitting-test.cc
            tests/compute/compute-texture-test.cc
            tests/raster/raster-test.cc
            tests/raster/mixed-route-test.cc
            tests/raster/mixed-route-query-test.cc
            tests/pipeline/mixed-route-ray-test.cc
            tests/barrier/footprint-barrier-test.cc
            tests/pipeline/module-bindings-test.cc
            tests/pipeline/pipeline_harness.cc
            tests/pipeline/depth-stencil-test.cc
            tests/pipeline/blend-test.cc
            tests/pipeline/raster-state-test.cc
            tests/pipeline/draw-params-test.cc
            tests/pipeline/vertex-input-test.cc
            tests/pipeline/dispatch-test.cc
            tests/pipeline/pixel-semantics-test.cc
            tests/pipeline/sampler-test.cc
            tests/pipeline/texture-shapes-test.cc
            tests/pipeline/stages-test.cc
            tests/pipeline/vertex-pipeline-atomics-test.cc
            tests/pipeline/ray-query-test.cc
            tests/pipeline/refit-test.cc
            tests/pipeline/partitioned-tlas-test.cc
            tests/pipeline/sgl-mesh-test.cc
            tests/pipeline/mesh-polyfill-test.cc
            tests/pipeline/mesh-polyfill-benchmark.cc
            tests/pipeline/geometry-polyfill-benchmark.cc
            tests/pipeline/tessellation-polyfill-benchmark.cc
            tests/pipeline/software-trace-test.cc
            tests/pipeline/raytracing-pipeline-test.cc
            tests/pipeline/ray-query-carried-test.cc
            # Frame-shaped: what creating render targets every frame costs against keeping them, per backend.
            tests/transient/transient-benchmark.cc
            tests/raytracing/blas-build-benchmark.cc
            tests/raytracing/blas-cost-benchmark.cc
            tests/buffer/rebar_buffer-benchmark.cc
        )
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_sgl_shaders
            NAMESPACE  sg::test::sgl_shaders
            SOURCE_DIR tests/shaders/sgl
            LANGUAGE   sgl
            MODULE_DIRS tests/shaders/sgl/modules
            SHADERS
                module:marking
                module:marking.tints
                module_marking.sgl:*
                module_tinting.sgl:*
                module_twin.sgl:*
                double_values.sgl:*
                affine_memory.sgl:*
                affine_packed.sgl:*
                constant_buffers.sgl:*
                quads.sgl:*
                textures.sgl:*
                ping_pong.sgl:*
                footprint.sgl:*
                layout.sgl:*
                sync.sgl:*
                binding_arrays.sgl:*
                unbounded_arrays.sgl:*
                sampler_arrays.sgl:*
                sticky_arrays.sgl:*
                sticky_arrays_traced.sgl:*
                bytes.sgl:*
                rects.sgl:*
                draws.sgl:*
                vertex_input.sgl:*
                dispatch.sgl:*
                raytracing.sgl:*
                ptlas_records.sgl:*
                raytracing_pipeline.sgl:*
                raytracing_subgroups.sgl:*
                raytracing_scenes.sgl:*
                raytracing_transforms.sgl:*
                raytracing_end_search.sgl:*
                raytracing_query_carried.sgl:*
                raytracing_open.sgl:*
                raytracing_callables.sgl:*
                raytracing_callables_used.sgl:*
                pixel_semantics.sgl:*
                view_unread.sgl:*
                sampling.sgl:*
                shapes.sgl:*
                stages.sgl:*
                vertex_pipeline_atomics.sgl:*
                geometry_bench.sgl:*
                tessellation_bench.sgl:*
                subgroups.sgl:*
                coherence.sgl:*
                float_specials.sgl:*
                diagnostics.sgl:*
                meshes.sgl:*
                sixteen_bit.sgl:*
                sixty_four_bit.sgl:*
                sixty_four_bit_shared.sgl:*
                sixty_four_bit_min_max.sgl:*
                double_maths.sgl:*
                array_equality.sgl:*
                partial_unroll.sgl:*
                struct_arrays.sgl:*
                matrix_arithmetic.sgl:*
                float_atomics.sgl:*
                differentiable_buffers.sgl:*
                splat_fitting.sgl:*
                option_formats.sgl:*
                norm16_images.sgl:*
                bgra8_image.sgl:*
        )
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_native_spirv
            NAMESPACE  sg::test::native_spirv
            SOURCE_DIR tests/shaders/sgl_native
            LANGUAGE   sgl
            NATIVE_SPIRV
            SHADERS
                native_spirv.sgl:*
        )
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_native_dxil
            NAMESPACE  sg::test::native_dxil
            SOURCE_DIR tests/shaders/sgl_native_dxil
            LANGUAGE   sgl
            NATIVE_DXIL
            SHADERS
                native_dxil.sgl:*
        )
        # The same stages three ways, which the mixed-route test links across routes.
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_mixed_text
            NAMESPACE  sg::test::mixed_text
            SOURCE_DIR tests/shaders/sgl_mixed
            LANGUAGE   sgl
            SHADERS
                mixed_link.sgl:*
                pixel_surface.sgl:*
                primitive_stages.sgl:*
                mesh_stages.sgl:*
                diagnostic_routes.sgl:*
                query_stages.sgl:*
                ray_stages.sgl:*
                double_routes.sgl:*
                pack_routes.sgl:*
        )
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_mixed_dxil
            NAMESPACE  sg::test::mixed_dxil
            SOURCE_DIR tests/shaders/sgl_mixed
            LANGUAGE   sgl
            NATIVE_DXIL
            SHADERS
                mixed_link.sgl:*
                pixel_surface.sgl:*
                primitive_stages.sgl:*
                mesh_stages.sgl:*
                diagnostic_routes.sgl:*
                query_stages.sgl:*
                ray_stages.sgl:*
                double_routes.sgl:*
                pack_routes.sgl:*
        )
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_mixed_spirv
            NAMESPACE  sg::test::mixed_spirv
            SOURCE_DIR tests/shaders/sgl_mixed
            LANGUAGE   sgl
            NATIVE_SPIRV
            SHADERS
                mixed_link.sgl:*
                pixel_surface.sgl:*
                primitive_stages.sgl:*
                mesh_stages.sgl:*
                diagnostic_routes.sgl:*
                query_stages.sgl:*
                ray_stages.sgl:*
                double_routes.sgl:*
                pack_routes.sgl:*
        )

        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_software_trace
            NAMESPACE  sg::test::software_trace
            SOURCE_DIR tests/shaders/sgl_software
            LANGUAGE   sgl
            SOFTWARE_TRACE
            SHADERS
                software_trace.sgl:*
                pipeline_motion.sgl:*
        )

        # The differential corpus: every file in it is an entry, so adding a shader is adding a file.
        # Its setups' modules are the contract between a corpus file and the C++ beside them (docs/differential-testing.md).
        target_sources(shaped-graphics-test PRIVATE
            tests/differential/differential.cc
            tests/differential/differential-test.cc
            tests/differential/interpreted.cc
            tests/differential/setups/setups.cc
        )
        # SGL's interpreter is the corpus's third opinion, checking each file against the setups' modules as the package does.
        target_link_libraries(shaped-graphics-test PRIVATE shaped-graphics-language)
        sc_target_source_paths(shaped-graphics-test PRIVATE SG_DIFFERENTIAL_SETUPS_DIR tests/differential/setups)
        # What another machine computed, which this one is held to; a refresh rewrites them in the source tree.
        sc_target_source_paths(shaped-graphics-test PRIVATE SG_DIFFERENTIAL_REFERENCES_DIR tests/differential/references)
        file(GLOB _sg_differential_corpus CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/tests/differential/corpus
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/differential/corpus/*.sgl)
        list(TRANSFORM _sg_differential_corpus APPEND ":*")
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_differential
            NAMESPACE  sg::test::differential
            SOURCE_DIR tests/differential/corpus
            LANGUAGE   sgl
            MODULE_DIRS tests/differential/setups
            SHADERS
                module:diff_words
                module:diff_floats
                module:diff_texels
                module:diff_raster
                module:diff_scene
                module:diff_targets
                module:diff_tallies
                module:diff_records
                ${_sg_differential_corpus}
        )
        # The stages a setup brings itself, such as the raster setup's vertex stage, compiled on each run's route.
        sc_add_shader_package(
            TARGET     shaped-graphics-test
            NAME       sg_test_differential_setups
            NAMESPACE  sg::test::differential_setups
            SOURCE_DIR tests/differential/setups/shaders
            LANGUAGE   sgl
            MODULE_DIRS tests/differential/setups
            SHADERS
                fullscreen.sgl:*
                layered.sgl:*
                read_samples.sgl:*
        )
    endif()

    # Browser test runner (Emscripten only); a no-op on native toolchains.
    sc_add_nexus_web_runner(shaped-graphics-test)
endif()

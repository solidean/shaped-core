cmake_minimum_required(VERSION 3.28)
project(shaped-shader-library LANGUAGES CXX)

# shaped-shader-library (slib::) is the shader package + hot-reload mechanism.
# Any target declares its own shader package via sc_add_shader_package (cmake/ShaderPackage.cmake), gets
# typed C++ symbols for its shaders, and gets hot reloading.
# Shader sources are reached only through a mounted slib::filesystem -- real_filesystem is the one adaptor
# that touches the disk.
add_library(shaped-shader-library
    src/shaped-shader-library/filesystem/memory_filesystem.cc
    src/shaped-shader-library/filesystem/embedded_filesystem.cc
    src/shaped-shader-library/filesystem/real_filesystem.cc
    src/shaped-shader-library/filesystem/mount_table.cc
    src/shaped-shader-library/filesystem/impl/path.cc
    src/shaped-shader-library/filesystem/impl/watch_registry.cc
    src/shaped-shader-library/binding/binding_groups.cc
    src/shaped-shader-library/binding/wgsl_declarations.cc
    src/shaped-shader-library/compiler/wgsl_compiler.cc
    src/shaped-shader-library/compiler/reserved_contract.cc
    src/shaped-shader-library/compiler/sgl_compiler.cc
    src/shaped-shader-library/compiler/available_compilers.cc
    src/shaped-shader-library/binding/impl/hlsl_binding_types.cc
    src/shaped-shader-library/binding/impl/hlsl_sampler_state.cc
    src/shaped-shader-library/binding/impl/hlsl_image_format.cc
    src/shaped-shader-library/binding/impl/hlsl_value_types.cc
    src/shaped-shader-library/binding/impl/hlsl_tokens.cc
    src/shaped-shader-library/shader_asset.cc
    src/shaped-shader-library/pipeline.cc
    src/shaped-shader-library/raytracing_pipeline.cc
    src/shaped-shader-library/shader_library.cc
    src/shaped-shader-library/impl/reload_watcher.cc
    src/shaped-shader-library/impl/sgl_emit_cache.cc
    src/shaped-shader-library/impl/sgl_module_artifacts.cc
    src/shaped-shader-library/impl/shader_bundle.cc
)

# Public headers (co-located in src/, grouped by topic).
# impl/ headers are internal -- reachable via the src/ include dir below, but intentionally not part of
# the public FILE_SET.
target_sources(shaped-shader-library
    PUBLIC
    FILE_SET public_headers
    TYPE HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
    FILES
    src/sgl_modules/accel.hh
    src/shaped-shader-library/fwd.hh
    src/shaped-shader-library/gpu_affine3.hh
    src/shaped-shader-library/gpu_bool.hh
    src/shaped-shader-library/gpu_mat3.hh
    src/shaped-shader-library/gpu_padded.hh
    src/shaped-shader-library/compiler/block_layout.hh
    src/shaped-shader-library/all.hh
    src/shaped-shader-library/filesystem/filesystem.hh
    src/shaped-shader-library/filesystem/watch.hh
    src/shaped-shader-library/filesystem/memory_filesystem.hh
    src/shaped-shader-library/filesystem/embedded_filesystem.hh
    src/shaped-shader-library/filesystem/real_filesystem.hh
    src/shaped-shader-library/filesystem/mount_table.hh
    src/shaped-shader-library/binding/binding_groups.hh
    src/shaped-shader-library/binding/wgsl_declarations.hh
    src/shaped-shader-library/compiler/wgsl_compiler.hh
    src/shaped-shader-library/compiler/sgl_compiler.hh
    src/shaped-shader-library/compiler/available_compilers.hh
    src/shaped-shader-library/compiler/shader_compiler.hh
    src/shaped-shader-library/shader_package.hh
    src/shaped-shader-library/shader_bundle.hh
    src/shaped-shader-library/shader_asset.hh
    src/shaped-shader-library/shader_library.hh
    src/shaped-shader-library/pipeline.hh
    src/shaped-shader-library/raytracing_pipeline.hh
    src/shaped-shader-library/impl/pipeline_field_support.hh
    src/shaped-shader-library/impl/pipeline_fields.hh
    src/shaped-shader-library/impl/sgl_library.hh
    src/shaped-shader-library/impl/sgl_emit_cache.hh
    src/shaped-shader-library/impl/sgl_module_artifacts.hh
    src/shaped-shader-library/impl/shader_bundle.hh
)

# SC_FROZEN_SHADERS is the root CMakeLists' whole-build switch; an add_subdirectory consumer that never set it is not frozen.
# Private: it changes what a library reads at run time, never a type a consumer sees.
target_compile_definitions(shaped-shader-library PRIVATE SLIB_FROZEN_SHADERS=$<BOOL:${SC_FROZEN_SHADERS}>)
# SC_SHADER_UNDEFINED is the root CMakeLists' switch, as slib::sgl_undefined_guard's value; a consumer that never set it guards nothing
if(SC_SHADER_UNDEFINED STREQUAL "DEFINE")
    target_compile_definitions(shaped-shader-library PRIVATE SLIB_SHADER_UNDEFINED=3)
elseif(SC_SHADER_UNDEFINED STREQUAL "REPORT")
    target_compile_definitions(shaped-shader-library PRIVATE SLIB_SHADER_UNDEFINED=2)
elseif(SC_SHADER_UNDEFINED STREQUAL "ABORT")
    target_compile_definitions(shaped-shader-library PRIVATE SLIB_SHADER_UNDEFINED=1)
else()
    target_compile_definitions(shaped-shader-library PRIVATE SLIB_SHADER_UNDEFINED=0)
endif()

# The OS file-watch backend behind real_filesystem::watch.
# real_filesystem and these are the only files in slib that reach the OS.
# A platform without one gets watch_backend_none: watch() reports that it cannot notify, and its caller polls.
# No compile definition goes with it -- nothing is gated on the answer, so nothing needs to agree on it.
if(WIN32)
    target_sources(shaped-shader-library PRIVATE src/shaped-shader-library/filesystem/impl/watch_backend_windows.cc)
else()
    target_sources(shaped-shader-library PRIVATE src/shaped-shader-library/filesystem/impl/watch_backend_none.cc)
endif()

target_compile_features(shaped-shader-library PUBLIC cxx_std_23)

# Expose "src" so '#include <shaped-shader-library/...>' works for consumers.
target_include_directories(shaped-shader-library
    PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
)

# shaped-graphics provides sg::compiled_shader / sg::shader_stage / sg::context (public API surface).
target_link_libraries(shaped-shader-library PUBLIC shaped-graphics)

# shaped-graphics-language is what the SGL compiler edge runs, and no header of slib names it.
# It is over clean-core alone, so it costs a consumer no graphics API and no toolchain.
target_link_libraries(shaped-shader-library PRIVATE shaped-graphics-language)

# The persistent tier of the SGL edge's cache.
# sgl_compiler_options only forward-declares its store, so a caller that hands one over links blob-cache itself.
target_link_libraries(shaped-shader-library PRIVATE blob-cache)

# What that tier keys on beside SGL's own fingerprint: the edge translates SGL's output, and an edit to it has to miss.
# sg's binding and capability headers are in it too, since the stored bytes hold their enums by number.
file(GLOB_RECURSE _slib_fingerprinted CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hh"
    "${CMAKE_CURRENT_SOURCE_DIR}/../shaped-graphics/src/shaped-graphics/binding/*.hh"
    "${CMAKE_CURRENT_SOURCE_DIR}/../shaped-graphics/src/shaped-graphics/context/capabilities.hh"
    "${CMAKE_CURRENT_SOURCE_DIR}/../shaped-graphics/src/shaped-graphics/resource/pixel_format.hh"
    "${CMAKE_CURRENT_SOURCE_DIR}/../shaped-graphics/src/shaped-graphics/resource/views.hh"
    "${CMAKE_CURRENT_SOURCE_DIR}/../shaped-graphics/src/shaped-graphics/barrier/footprint.hh")
sc_add_source_fingerprint(shaped-shader-library
    FUNCTION slib::impl::sgl_edge_fingerprint
    HEADER shaped-shader-library/impl/sgl_emit_cache.hh
    FILES ${_slib_fingerprinted})

target_compile_options(shaped-shader-library
    PUBLIC
    $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>
)

# The HLSL -> DXIL compiler is optional: DXC is Windows-only and fetched on demand, so slib's own surface
# -- packages, mounts, reload -- builds and is tested everywhere without it.
# SLIB_HAS_DXC is PUBLIC because dxc_compiler.hh gates its declaration on it, so a consumer must see the
# same answer.
# It changes no type's layout, only whether one factory exists.
if(SC_HAS_DXC_COMPILER)
    target_sources(shaped-shader-library PRIVATE src/shaped-shader-library/compiler/dxc_compiler.cc)
    target_sources(shaped-shader-library
        PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
        FILES src/shaped-shader-library/compiler/dxc_compiler.hh
    )
    target_link_libraries(shaped-shader-library PRIVATE shaped-shader-compiler-dxc)
    target_compile_definitions(shaped-shader-library PUBLIC SLIB_HAS_DXC=1)
else()
    target_compile_definitions(shaped-shader-library PUBLIC SLIB_HAS_DXC=0)
endif()

# The MSL -> metallib compiler, on the same terms as the DXC arm above.
# Its target exists on Apple alone, and it needs no toolchain of its own to build — shaped-shader-compiler-msl
# resolves `xcrun metal` at run time and falls back to MSL source where there is none.
# This is also what carries an SGL package to metal: create_sgl_compiler(create_metal_compiler()).
# The SGL edge asks each compile for the MSL version its text needs, so the inner compiler takes no setting.
if(TARGET shaped-shader-compiler-msl)
    target_sources(shaped-shader-library PRIVATE src/shaped-shader-library/compiler/metal_compiler.cc)
    target_sources(shaped-shader-library
        PUBLIC
        FILE_SET public_headers
        TYPE HEADERS
        BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
        FILES src/shaped-shader-library/compiler/metal_compiler.hh
    )
    target_link_libraries(shaped-shader-library PRIVATE shaped-shader-compiler-msl)
    target_compile_definitions(shaped-shader-library PUBLIC SLIB_HAS_METAL=1)
else()
    target_compile_definitions(shaped-shader-library PUBLIC SLIB_HAS_METAL=0)
endif()

# Test binary. Named *-test so the dev.py runner discovers it.
if(SC_BUILD_TESTS)
    add_executable(shaped-shader-library-test
        tests/main.cc
        tests/gpu_bool-test.cc
        tests/filesystem/path-test.cc
        tests/filesystem/filesystem-test.cc
        tests/filesystem/real_filesystem-test.cc
        tests/filesystem/mount_table-test.cc
        tests/filesystem/watch-test.cc
        tests/shader_library-test.cc
        tests/compile_source-test.cc
        tests/shader_bundle-test.cc
        tests/hot_reload-test.cc
        tests/shader_package-test.cc
        tests/dxc_compiler-test.cc
        tests/wgsl_compiler-test.cc
        tests/sgl_compiler-test.cc
        tests/sgl_emit_cache-test.cc
        tests/sgl_module_artifacts-test.cc
        tests/sgl_options-test.cc
        tests/sgl_layout-test.cc
        tests/sgl_struct_cases-test.cc
        tests/sgl_file_namespaces-test.cc
        tests/sgl_modules-test.cc
        tests/metal_compiler-test.cc
        tests/pipeline-test.cc
        tests/raytracing_pipeline-test.cc
        tests/binding/binding_groups-test.cc
        tests/binding/wgsl_declarations-test.cc
    )
    # Most of it is SGL's compiler, which Debug runs an order of magnitude slower: about four minutes on debug-clang.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        sc_nexus_binary(shaped-shader-library-test KINDS tests TIMEOUT 900)
    else()
        sc_nexus_binary(shaped-shader-library-test KINDS tests)
    endif()

    # The binding corpus is one data file both parsers are checked against -- this one, and the build-time
    # generator's once it exists. Baked in at configure time so the test needs no path into the source tree,
    # and CMAKE_CONFIGURE_DEPENDS is what makes editing it re-run this.
    # The delimiter is chosen so nothing in HLSL can close the raw string accidentally.
    set(_slib_corpus_source "${CMAKE_CURRENT_SOURCE_DIR}/tests/data/binding-corpus.txt")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_slib_corpus_source}")
    file(READ "${_slib_corpus_source}" _slib_corpus_text)

    # MSVC caps ONE string literal at 16380 bytes and truncates past it with C2026, and the corpus passed that
    # the moment it grew past a couple of dozen cases.
    # Adjacent literals are concatenated only AFTER that per-literal limit applies, so the corpus goes out as a
    # run of chunks -- the same answer sc_add_shader_package reached for an embedded shader.
    #
    # Chunks end at a NEWLINE rather than at a byte offset, which matters here in a way it does not there: the
    # corpus carries the pass's own error messages, em dashes and all, and a split inside a UTF-8 sequence would
    # leave half a character at the end of one literal and half at the start of the next.
    set(_slib_corpus_chunk_bytes 8000)
    string(LENGTH "${_slib_corpus_text}" _slib_corpus_length)
    set(_slib_corpus_literals "")
    set(_slib_corpus_at 0)
    while(_slib_corpus_at LESS _slib_corpus_length)
        math(EXPR _slib_corpus_remaining "${_slib_corpus_length} - ${_slib_corpus_at}")
        set(_slib_corpus_take ${_slib_corpus_chunk_bytes})
        if(NOT _slib_corpus_remaining GREATER _slib_corpus_take)
            set(_slib_corpus_take ${_slib_corpus_remaining})
        else()
            # Back up to the last newline in the candidate chunk, so no boundary lands mid-character.
            string(SUBSTRING "${_slib_corpus_text}" ${_slib_corpus_at} ${_slib_corpus_take} _slib_corpus_chunk)
            string(FIND "${_slib_corpus_chunk}" "\n" _slib_corpus_newline REVERSE)
            # GREATER -1, not 0: a chunk whose only newline is its very first byte still splits there.
            if(_slib_corpus_newline GREATER -1)
                math(EXPR _slib_corpus_take "${_slib_corpus_newline} + 1")
            endif()
        endif()

        string(SUBSTRING "${_slib_corpus_text}" ${_slib_corpus_at} ${_slib_corpus_take} _slib_corpus_chunk)
        string(APPEND _slib_corpus_literals "\n    R\"slibcorpus(${_slib_corpus_chunk})slibcorpus\"")
        math(EXPR _slib_corpus_at "${_slib_corpus_at} + ${_slib_corpus_take}")
    endwhile()

    set(_slib_corpus_generated "${CMAKE_CURRENT_BINARY_DIR}/generated/binding_corpus.generated.cc")
    file(WRITE "${_slib_corpus_generated}"
"// Generated from tests/data/binding-corpus.txt by shaped-shader-library's CMakeLists. Do not edit.\n"
"#include <binding/binding_corpus.hh>\n"
"\n"
"namespace\n"
"{\n"
"constexpr char const* k_corpus =${_slib_corpus_literals};\n"
"} // namespace\n"
"\n"
"cc::string_view slib_test::binding_corpus_text() { return k_corpus; }\n"
)
    target_sources(shaped-shader-library-test PRIVATE "${_slib_corpus_generated}")
    target_include_directories(shaped-shader-library-test PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    # The pipeline test compares the committed impl/pipeline_fields.hh against what the SGL compiler generates now.
    sc_target_source_paths(shaped-shader-library-test PRIVATE SLIB_SOURCE_DIR .)

    # The pipeline test walks the SGL prelude, which slib itself links privately.
    target_link_libraries(shaped-shader-library-test PRIVATE shaped-shader-library shaped-graphics-language blob-cache nexus)
    # babel-data reads back the DXIL DXC writes, to test what SGL's text leads it to.
    target_link_libraries(shaped-shader-library-test PRIVATE babel-data)
    if(TARGET shaped-shader-compiler-dxc)
        target_sources(shaped-shader-library-test PRIVATE
            tests/sgl-native-compile-benchmark.cc
            tests/sgl-double-maths-spirv-test.cc
            tests/sgl-draw-start-dxil-test.cc
            tests/sgl-flat-discard-dxil-test.cc
            tests/sgl-hit-object-spirv-test.cc
            tests/sgl-link-dxil-test.cc
            tests/sgl-loop-hint-dxil-test.cc
            tests/sgl-native-dxil-test.cc
            tests/sgl-native-line-table-test.cc
            tests/sgl-pow-forms-dxil-test.cc
            tests/sgl-real-shaders-test.cc
            tests/sgl-recompute-dxil-test.cc
            tests/sgl-signed-wrap-dxil-test.cc
            tests/sgl-shader-model-floor-test.cc
            tests/sgl-signature-golden-test.cc
        )
        target_link_libraries(shaped-shader-library-test PRIVATE shaped-shader-compiler-dxc)
    endif()

    # slib declares a package of its own: the codegen has to be exercised by something, and the library that
    # ships sc_add_shader_package is the honest place for it.
    sc_add_shader_package(
        TARGET     shaped-shader-library-test
        NAME       slib_test_shaders
        NAMESPACE  slib_test::shaders
        SOURCE_DIR tests/shaders
        LANGUAGE   hlsl
        SHADERS
            invert.hlsl:compute:main
            blit.hlsl:vertex:main_vs
            blit.hlsl:fragment:main_ps
            shade.hlsl:compute:main
            mesh.hlsl:vertex:main_vs
            mesh.hlsl:fragment:main_ps
            frame_bindings.hlsli:binding:frame_bindings
            mesh.hlsl:vertex_input:vs_input
            mesh.hlsl:vertex_input:instance_input
            mesh.hlsl:payload:trace_payload
            shade.hlsl:constants:gConstants
    )

    # And one in SGL, which names its fragment stage `pixel` and generates no mirror yet.
    # One source for every format: the SGL compiler edge picks the text per target.
    sc_add_shader_package(
        TARGET     shaped-shader-library-test
        NAME       slib_test_sgl_shaders
        NAMESPACE  slib_test::sgl_shaders
        SOURCE_DIR tests/shaders-sgl
        LANGUAGE   sgl
        SHADERS
            cube.sgl:vertex:main_vs
            cube.sgl:pixel:main_ps
            double_values.sgl:compute:main
            listed.sgl:compute:spread
            scaled.sgl:*
            blended.sgl:*
            tapped.sgl:*
            host_layout.sgl:*
            twin_a.sgl:*
            twin_b.sgl:*
            slib_test.sgl:*
            struct_cases.sgl:*
            weakened.sgl:*
    )

    # And one in MSL, which only slib's metal compiler compiles.
    if(APPLE)
        sc_add_shader_package(
            TARGET     shaped-shader-library-test
            NAME       slib_test_msl_shaders
            NAMESPACE  slib_test::msl_shaders
            SOURCE_DIR tests/shaders-msl
            LANGUAGE   msl
            SHADERS
                doubled.metal:compute:main_cs
        )
    endif()

    # Browser test runner (Emscripten only); a no-op on native toolchains.
    sc_add_nexus_web_runner(shaped-shader-library-test)
endif()

# `pipeline-stats`, what the vulkan driver reports of an SGL entry point's pipeline on both SPIR-V routes.
if(SC_BUILD_TOOLS AND TARGET shaped-graphics-vulkan AND SC_HAS_DXC_COMPILER)
    add_executable(pipeline-stats tools/pipeline-stats/main.cc)
    sc_nexus_binary(pipeline-stats KINDS tool)
    target_link_libraries(pipeline-stats PRIVATE shaped-shader-library shaped-graphics-vulkan nexus)
    if(WIN32)
        sc_stage_runtime_dlls(pipeline-stats TAG pipeline-stats-dxc DLLS ${DXC_RUNTIME_DLLS})
    endif()
endif()

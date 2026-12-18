cmake_minimum_required(VERSION 3.28)
project(shaped-graphics-language LANGUAGES CXX)

# SGL's whole toolchain is this one library: compiler, linter, formatter and language server share the same trees.
# A command-line compiler is a thin tool over it, not a second implementation.
#
# The syntactic half, the AST pass, the check pass and the emitters need clean-core and nothing else.
# It must stay that way: an editor integration links this to parse, and should not pull in a graphics API to do it.
add_library(shaped-graphics-language
    src/shaped-graphics-language/float_environment.cc
    src/shaped-graphics-language/fwd.cc

    src/shaped-graphics-language/source/diagnostic.cc
    src/shaped-graphics-language/source/format_diagnostic.cc

    src/shaped-graphics-language/lines/line_tree.cc

    src/shaped-graphics-language/tokens/token.cc
    src/shaped-graphics-language/tokens/tokenizer.cc

    src/shaped-graphics-language/groups/grouper.cc

    src/shaped-graphics-language/forms/form_parser.cc

    src/shaped-graphics-language/syntax/parsed_file.cc

    src/shaped-graphics-language/debug/dump.cc
    src/shaped-graphics-language/debug/dump_trees.cc

    src/shaped-graphics-language/ast/build.cc
    src/shaped-graphics-language/ast/build_decl.cc
    src/shaped-graphics-language/ast/build_expr.cc
    src/shaped-graphics-language/ast/build_stmt.cc
    src/shaped-graphics-language/ast/dump.cc

    src/shaped-graphics-language/builtins/register.cc
    src/shaped-graphics-language/builtins/impl/soft_math.cc
    src/shaped-graphics-language/builtins/register_64_bit_math.cc
    src/shaped-graphics-language/builtins/register_double_math.cc
    src/shaped-graphics-language/builtins/register_bit_math.cc
    src/shaped-graphics-language/builtins/register_bytes.cc
    src/shaped-graphics-language/builtins/register_math.cc
    src/shaped-graphics-language/builtins/ordered_text.cc
    src/shaped-graphics-language/builtins/register_sync.cc
    src/shaped-graphics-language/builtins/register_derivatives.cc
    src/shaped-graphics-language/builtins/register_subgroups.cc
    src/shaped-graphics-language/builtins/register_raytracing.cc
    src/shaped-graphics-language/builtins/register_target.cc
    src/shaped-graphics-language/check/check_specialization.cc
    src/shaped-graphics-language/check/check_target_text.cc
    src/shaped-graphics-language/builtins/register_conversions.cc
    src/shaped-graphics-language/builtins/register_scalar_math.cc
    src/shaped-graphics-language/builtins/register_textures.cc
    src/shaped-graphics-language/builtins/register_transforms.cc
    src/shaped-graphics-language/builtins/register_types.cc
    src/shaped-graphics-language/builtins/register_vector_math.cc
    src/shaped-graphics-language/builtins/registry.cc

    src/shaped-graphics-language/check/reserved_bindings.cc
    src/shaped-graphics-language/check/source_lines.cc
    src/shaped-graphics-language/legalize/legalize_prints.cc
    src/shaped-graphics-language/legalize/legalize_workgroup.cc
    src/shaped-graphics-language/ir/ir.cc
    src/shaped-graphics-language/ir/pipeline.cc
    src/shaped-graphics-language/ir/cleanup.cc
    src/shaped-graphics-language/ir/invariant.cc
    src/shaped-graphics-language/ir/chain_sums.cc
    src/shaped-graphics-language/ir/load_parts.cc
    src/shaped-graphics-language/ir/recompute.cc
    src/shaped-graphics-language/ir/regroup.cc
    src/shaped-graphics-language/ir/flatten.cc
    src/shaped-graphics-language/ir/lower.cc
    src/shaped-graphics-language/ir/lower_call.cc
    src/shaped-graphics-language/ir/lower_query.cc
    src/shaped-graphics-language/ir/lower_ray.cc
    src/shaped-graphics-language/ir/lower_expr.cc
    src/shaped-graphics-language/ir/lower_memory.cc
    src/shaped-graphics-language/ir/lower_stage.cc
    src/shaped-graphics-language/ir/spirv/spirv.cc
    src/shaped-graphics-language/ir/spirv/impl/writer.cc
    src/shaped-graphics-language/ir/spirv/impl/writer_declarations.cc
    src/shaped-graphics-language/ir/spirv/impl/writer_lines.cc
    src/shaped-graphics-language/ir/spirv/impl/writer_operations.cc
    src/shaped-graphics-language/ir/spirv/impl/writer_variables.cc
    src/shaped-graphics-language/ir/dominance.cc
    src/shaped-graphics-language/ir/integer_compare.cc
    src/shaped-graphics-language/ir/simplify.cc
    src/shaped-graphics-language/ir/ssa.cc
    src/shaped-graphics-language/ir/tables.cc
    src/shaped-graphics-language/ir/verify.cc
    src/shaped-graphics-language/ir/dxil/dxil.cc
    src/shaped-graphics-language/ir/dxil/signature.cc
    src/shaped-graphics-language/ir/dxil/impl/container.cc
    src/shaped-graphics-language/ir/dxil/impl/llvm.cc
    src/shaped-graphics-language/ir/dxil/impl/llvm_bitcode.cc
    src/shaped-graphics-language/ir/dxil/impl/llvm_passes.cc
    src/shaped-graphics-language/ir/dxil/impl/writer.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_math.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_memory.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_lines.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_query.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_ray.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_resources.cc
    src/shaped-graphics-language/ir/dxil/impl/writer_stage.cc

    src/shaped-graphics-language/check/artifact.cc
    src/shaped-graphics-language/check/own_part.cc
    src/shaped-graphics-language/check/relocate.cc
    src/shaped-graphics-language/check/check.cc
    src/shaped-graphics-language/check/check_driver.cc
    src/shaped-graphics-language/check/check_arrays.cc
    src/shaped-graphics-language/check/check_local_indices.cc
    src/shaped-graphics-language/check/check_case.cc
    src/shaped-graphics-language/check/check_struct_cases.cc
    src/shaped-graphics-language/check/check_assignments.cc
    src/shaped-graphics-language/check/check_constants.cc
    src/shaped-graphics-language/check/check_decl.cc
    src/shaped-graphics-language/check/check_pipeline.cc
    src/shaped-graphics-language/check/check_expr.cc
    src/shaped-graphics-language/check/check_calls.cc
    src/shaped-graphics-language/check/check_diff.cc
    src/shaped-graphics-language/check/check_overloads.cc
    src/shaped-graphics-language/check/check_features.cc
    src/shaped-graphics-language/check/check_options.cc
    src/shaped-graphics-language/check/check_footprint.cc
    src/shaped-graphics-language/check/check_allowances.cc
    src/shaped-graphics-language/check/check_resources.cc
    src/shaped-graphics-language/check/check_stages.cc
    src/shaped-graphics-language/check/check_raytracing.cc
    src/shaped-graphics-language/check/check_query.cc
    src/shaped-graphics-language/check/check_generics.cc
    src/shaped-graphics-language/check/check_modules.cc
    src/shaped-graphics-language/check/check_stmt.cc
    src/shaped-graphics-language/check/check_test.cc
    src/shaped-graphics-language/check/uniformity.cc
    src/shaped-graphics-language/check/dump.cc
    src/shaped-graphics-language/check/flat.cc
    src/shaped-graphics-language/check/flat_builder.cc
    src/shaped-graphics-language/check/structural_hash.cc
    src/shaped-graphics-language/check/flatten.cc
    src/shaped-graphics-language/check/flatten_expr.cc
    src/shaped-graphics-language/check/flatten_call.cc
    src/shaped-graphics-language/check/flatten_struct_cases.cc
    src/shaped-graphics-language/check/flatten_stmt.cc
    src/shaped-graphics-language/check/flatten_query.cc
    src/shaped-graphics-language/check/flatten_diff.cc
    src/shaped-graphics-language/check/flatten_diff_lower.cc
    src/shaped-graphics-language/check/flatten_diff_forward.cc
    src/shaped-graphics-language/check/flatten_diff_straighten.cc
    src/shaped-graphics-language/check/flatten_diff_backward.cc
    src/shaped-graphics-language/check/footprint.cc

    src/shaped-graphics-language/legalize/core.cc
    src/shaped-graphics-language/legalize/legalize_cases.cc
    src/shaped-graphics-language/legalize/legalize_exits.cc
    src/shaped-graphics-language/legalize/legalize_exprs.cc
    src/shaped-graphics-language/legalize/legalize_guards.cc
    src/shaped-graphics-language/legalize/legalize_grid.cc
    src/shaped-graphics-language/legalize/legalize_geometry.cc
    src/shaped-graphics-language/legalize/legalize_tessellation.cc
    src/shaped-graphics-language/legalize/legalize_mesh.cc
    src/shaped-graphics-language/legalize/legalize_task.cc
    src/shaped-graphics-language/legalize/legalize_polyfill.cc
    src/shaped-graphics-language/legalize/legalize_lengths.cc
    src/shaped-graphics-language/legalize/legalize_selects.cc
    src/shaped-graphics-language/legalize/legalize_powers.cc
    src/shaped-graphics-language/legalize/legalize_remainders.cc
    src/shaped-graphics-language/legalize/legalize_erase.cc
    src/shaped-graphics-language/legalize/legalize_lets.cc
    src/shaped-graphics-language/legalize/legalize_onces.cc

    src/shaped-graphics-language/interpret/interpret.cc
    src/shaped-graphics-language/interpret/impl/bounds.cc
    src/shaped-graphics-language/interpret/textures.cc

    src/shaped-graphics-language/test/run_tests.cc

    src/shaped-graphics-language/emit/emit.cc
    src/shaped-graphics-language/emit/reserved_words.cc
    src/shaped-graphics-language/emit/impl/discard_forms.cc
    src/shaped-graphics-language/emit/impl/hlsl.cc
    src/shaped-graphics-language/emit/impl/layout.cc
    src/shaped-graphics-language/emit/impl/memory_form.cc
    src/shaped-graphics-language/emit/impl/memory_access.cc
    src/shaped-graphics-language/emit/impl/msl.cc
    src/shaped-graphics-language/emit/impl/payload_access.cc
    src/shaped-graphics-language/emit/impl/plan.cc
    src/shaped-graphics-language/emit/impl/text_writer.cc
    src/shaped-graphics-language/emit/impl/wgsl.cc

    src/shaped-graphics-language/driver/compile_to_text.cc
    src/shaped-graphics-language/driver/test_source.cc
    src/shaped-graphics-language/driver/describe.cc
    src/shaped-graphics-language/driver/link.cc
    src/shaped-graphics-language/driver/pipeline_fields.cc
    src/shaped-graphics-language/driver/impl/front_end.cc
    src/shaped-graphics-language/driver/shared_library.cc
    src/shaped-graphics-language/driver/prelude.cc
    src/shaped-graphics-language/driver/classify.cc
    src/shaped-graphics-language/driver/inferred_results.cc
    src/shaped-graphics-language/driver/unannotated_bindings.cc
    src/shaped-graphics-language/driver/references.cc
    src/shaped-graphics-language/driver/signatures.cc
    src/shaped-graphics-language/driver/format.cc
    src/shaped-graphics-language/driver/outline.cc
    src/shaped-graphics-language/driver/module_manifest.cc
    src/shaped-graphics-language/driver/dependencies.cc
    src/shaped-graphics-language/driver/completions.cc
)

# The prelude is five files, and four of them are embedded, as is prelude/accel.sgl, the module `accel` SGL ships.
# prelude/builtins.sgl is GENERATED from the C++ builtin registry and committed.
# The library produces the same text in memory, so it never reads that file.
# prelude/core.sgl, prelude/raytracing.sgl, prelude/tessellation.sgl and prelude/geometry.sgl are hand-written SGL, and the library carries their text: a page has no filesystem and a shipped binary no source tree.
# Baked in at configure time, and CMAKE_CONFIGURE_DEPENDS is what makes an edit of the file re-run this.
#
# MSVC caps ONE string literal at 16380 bytes, and adjacent literals are joined only after that limit applies.
# So the text goes out as a run of chunks that end at a newline, which also keeps a UTF-8 sequence in one piece.
# One hand-written prelude file as C++ string literals, in chunks that each end at a newline, into `out_var`.
function(_sgl_embed_prelude source out_var)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
    file(READ "${source}" _text)
    set(_chunk_bytes 8000)
    string(LENGTH "${_text}" _length)
    set(_literals "")
    set(_at 0)
    while(_at LESS _length)
        math(EXPR _remaining "${_length} - ${_at}")
        set(_take ${_chunk_bytes})
        if(NOT _remaining GREATER _take)
            set(_take ${_remaining})
        else()
            string(SUBSTRING "${_text}" ${_at} ${_take} _chunk)
            string(FIND "${_chunk}" "\n" _newline REVERSE)
            if(_newline GREATER -1)
                math(EXPR _take "${_newline} + 1")
            endif()
        endif()
        string(SUBSTRING "${_text}" ${_at} ${_take} _chunk)
        string(APPEND _literals "\n    R\"sglprelude(${_chunk})sglprelude\"")
        math(EXPR _at "${_at} + ${_take}")
    endwhile()
    # An empty file is a valid prelude, and no literal at all is not valid C++.
    if(_literals STREQUAL "")
        set(_literals " \"\"")
    endif()
    set(${out_var} "${_literals}" PARENT_SCOPE)
endfunction()

_sgl_embed_prelude("${CMAKE_CURRENT_SOURCE_DIR}/prelude/core.sgl" _sgl_prelude_literals)
_sgl_embed_prelude("${CMAKE_CURRENT_SOURCE_DIR}/prelude/raytracing.sgl" _sgl_raytracing_literals)
_sgl_embed_prelude("${CMAKE_CURRENT_SOURCE_DIR}/prelude/tessellation.sgl" _sgl_tessellation_literals)
_sgl_embed_prelude("${CMAKE_CURRENT_SOURCE_DIR}/prelude/geometry.sgl" _sgl_geometry_literals)
_sgl_embed_prelude("${CMAKE_CURRENT_SOURCE_DIR}/prelude/accel.sgl" _sgl_accel_literals)

# Written only when it differs, so a configure that changes nothing recompiles nothing.
# Not file(CONFIGURE): SGL spells an attribute `@name`, and two of them on one line would read as a CMake variable.
set(_sgl_prelude_generated "${CMAKE_CURRENT_BINARY_DIR}/generated/prelude.generated.cc")
set(_sgl_prelude_cc
"// Generated from prelude/core.sgl, prelude/raytracing.sgl, prelude/tessellation.sgl, prelude/geometry.sgl and prelude/accel.sgl by shaped-graphics-language's CMakeLists. Do not edit.
#include <shaped-graphics-language/driver/prelude.hh>

namespace
{
constexpr char const* k_prelude =${_sgl_prelude_literals};
constexpr char const* k_raytracing =${_sgl_raytracing_literals};
constexpr char const* k_tessellation =${_sgl_tessellation_literals};
constexpr char const* k_geometry =${_sgl_geometry_literals};
constexpr char const* k_accel =${_sgl_accel_literals};
} // namespace

cc::string_view sgl::impl::embedded_core_prelude() { return k_prelude; }
cc::string_view sgl::impl::embedded_raytracing_prelude() { return k_raytracing; }
cc::string_view sgl::impl::embedded_tessellation_prelude() { return k_tessellation; }
cc::string_view sgl::impl::embedded_geometry_prelude() { return k_geometry; }
cc::string_view sgl::impl::embedded_accel_module() { return k_accel; }
")
set(_sgl_prelude_existing "")
if(EXISTS "${_sgl_prelude_generated}")
    file(READ "${_sgl_prelude_generated}" _sgl_prelude_existing)
endif()
if(NOT _sgl_prelude_existing STREQUAL _sgl_prelude_cc)
    file(WRITE "${_sgl_prelude_generated}" "${_sgl_prelude_cc}")
endif()
target_sources(shaped-graphics-language PRIVATE "${_sgl_prelude_generated}")

# What a persistent cache of the compiler's output keys on: every source the compiler is built from, prelude included.
file(GLOB_RECURSE _sgl_fingerprinted CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hh"
    "${CMAKE_CURRENT_SOURCE_DIR}/prelude/*.sgl")
sc_add_source_fingerprint(shaped-graphics-language
    FUNCTION sgl::compiler_fingerprint
    HEADER shaped-graphics-language/driver/compile_to_text.hh
    FILES ${_sgl_fingerprinted})

# Public headers live co-located in src/ for better editor experience.
# FILE_SET models the public API explicitly (install/export, IDEs, etc.).
target_sources(shaped-graphics-language
    PUBLIC
    FILE_SET public_headers
    TYPE HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
    FILES
    src/shaped-graphics-language/float_environment.hh
    src/shaped-graphics-language/fwd.hh

    src/shaped-graphics-language/source/diagnostic.hh
    src/shaped-graphics-language/source/format_diagnostic.hh
    src/shaped-graphics-language/source/source_span.hh

    src/shaped-graphics-language/lines/line.hh
    src/shaped-graphics-language/lines/line_tree.hh

    src/shaped-graphics-language/tokens/token.hh
    src/shaped-graphics-language/tokens/tokenizer.hh

    src/shaped-graphics-language/groups/group.hh
    src/shaped-graphics-language/groups/grouper.hh

    src/shaped-graphics-language/forms/form.hh
    src/shaped-graphics-language/forms/form_parser.hh

    src/shaped-graphics-language/syntax/ids.hh
    src/shaped-graphics-language/syntax/parsed_file.hh

    src/shaped-graphics-language/debug/dump.hh

    src/shaped-graphics-language/ast/build.hh
    src/shaped-graphics-language/ast/decl.hh
    src/shaped-graphics-language/ast/dump.hh
    src/shaped-graphics-language/ast/expr.hh
    src/shaped-graphics-language/ast/file_ast.hh
    src/shaped-graphics-language/ast/ids.hh
    src/shaped-graphics-language/ast/parts.hh
    src/shaped-graphics-language/ast/stmt.hh
    src/shaped-graphics-language/ast/impl/builder.hh

    src/shaped-graphics-language/builtins/ids.hh
    src/shaped-graphics-language/builtins/impl/soft_math.hh
    src/shaped-graphics-language/builtins/register.hh
    src/shaped-graphics-language/builtins/registry.hh
    src/shaped-graphics-language/builtins/subgroup_calls.hh
    src/shaped-graphics-language/builtins/texture_calls.hh

    src/shaped-graphics-language/check/artifact.hh
    src/shaped-graphics-language/check/check.hh
    src/shaped-graphics-language/check/checked_module.hh
    src/shaped-graphics-language/check/dump.hh
    src/shaped-graphics-language/check/flat.hh
    src/shaped-graphics-language/check/footprint.hh
    src/shaped-graphics-language/check/flat_builder.hh
    src/shaped-graphics-language/check/structural_hash.hh
    src/shaped-graphics-language/check/ids.hh
    src/shaped-graphics-language/check/resources.hh
    src/shaped-graphics-language/check/symbols.hh
    src/shaped-graphics-language/check/impl/checker.hh
    src/shaped-graphics-language/check/impl/fields.hh

    src/shaped-graphics-language/legalize/core.hh
    src/shaped-graphics-language/legalize/legalize.hh
    src/shaped-graphics-language/legalize/impl/legalizer.hh
    src/shaped-graphics-language/legalize/impl/walk.hh

    src/shaped-graphics-language/interpret/impl/bounds.hh
    src/shaped-graphics-language/interpret/impl/textures.hh
    src/shaped-graphics-language/interpret/interpret.hh
    src/shaped-graphics-language/interpret/scalar.hh

    src/shaped-graphics-language/test/run_tests.hh

    src/shaped-graphics-language/emit/emit.hh
    src/shaped-graphics-language/emit/reserved_words.hh
    src/shaped-graphics-language/emit/impl/dialect.hh
    src/shaped-graphics-language/emit/impl/discard_forms.hh
    src/shaped-graphics-language/emit/impl/layout.hh
    src/shaped-graphics-language/emit/impl/memory_form.hh
    src/shaped-graphics-language/emit/impl/plan.hh

    src/shaped-graphics-language/driver/compile_to_text.hh
    src/shaped-graphics-language/driver/test_source.hh
    src/shaped-graphics-language/driver/describe.hh
    src/shaped-graphics-language/driver/link.hh
    src/shaped-graphics-language/driver/pipeline_fields.hh
    src/shaped-graphics-language/driver/impl/front_end.hh
    src/shaped-graphics-language/driver/impl/emit_text.hh
    src/shaped-graphics-language/driver/library_file.hh
    src/shaped-graphics-language/driver/prelude.hh
    src/shaped-graphics-language/driver/classify.hh
    src/shaped-graphics-language/driver/inferred_results.hh
    src/shaped-graphics-language/driver/unannotated_bindings.hh
)

# Require at least C++23 for this target; the final -std is chosen by the top-level project.
target_compile_features(shaped-graphics-language PUBLIC cxx_std_23)

# Expose "src" so '#include <shaped-graphics-language/...>' works for consumers.
target_include_directories(shaped-graphics-language PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")

target_link_libraries(shaped-graphics-language PUBLIC clean-core)

# Enable conforming preprocessor for MSVC
target_compile_options(shaped-graphics-language PUBLIC $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>)

# `sgl`, the command line of the toolchain: a nexus binary whose jobs are COMMANDs, `sgl prelude`, `sgl emit` and `sgl bench` so far.
# It lives with the library because it is nothing but the library behind an argument parser.
# Run it through `uv run dev.py run sgl -- <command> …`; `dev.py check`'s `sgl-prelude` step does.
# Gated like tools/: a dependent that adds shaped-core as a subdirectory wants the library and not our binaries.
# SC_BUILD_SGL builds it without the other tools, for a dependent whose SGL shader packages compile with it.
if(SC_BUILD_TOOLS OR SC_BUILD_SGL)
    # The Language Server Protocol, knowing no SGL: it links clean-core and babel-data alone, so an SGL include in it
    # fails to compile. It is what a shared LSP library would be extracted from.
    add_library(sgl-lsp-protocol STATIC
        tools/sgl/lsp/protocol/fwd.hh
        tools/sgl/lsp/protocol/fwd.cc
        tools/sgl/lsp/protocol/json.hh
        tools/sgl/lsp/protocol/types.hh
        tools/sgl/lsp/protocol/types.cc
        tools/sgl/lsp/protocol/framing.hh
        tools/sgl/lsp/protocol/framing.cc
        tools/sgl/lsp/protocol/text_index.hh
        tools/sgl/lsp/protocol/text_index.cc
        tools/sgl/lsp/protocol/documents.hh
        tools/sgl/lsp/protocol/documents.cc
        tools/sgl/lsp/protocol/server.hh
        tools/sgl/lsp/protocol/server.cc
        tools/sgl/lsp/protocol/log_listener.hh
        tools/sgl/lsp/protocol/log_listener.cc
        tools/sgl/lsp/protocol/stdio_host.hh
        tools/sgl/lsp/protocol/stdio_host.cc
    )
    target_link_libraries(sgl-lsp-protocol PUBLIC clean-core babel-data)

    add_executable(sgl
        tools/sgl/main.cc
        tools/sgl/files.hh
        tools/sgl/module_dirs.hh
        tools/sgl/module_dirs.cc
        tools/sgl/describe_command.cc
        tools/sgl/bench_command.cc
        tools/sgl/emit_command.cc
        tools/sgl/link_command.cc
        tools/sgl/prelude_command.cc
        tools/sgl/scan_command.cc
        tools/sgl/test_command.cc
        tools/sgl/format_command.cc
        tools/sgl/lsp_command.cc
        tools/sgl/build_stamp.hh
        tools/sgl/version_command.cc
        # the SGL half of the language server, which translates what the library answers into LSP
        tools/sgl/lsp/analysis.hh
        tools/sgl/lsp/analysis.cc
        tools/sgl/lsp/features.hh
        tools/sgl/lsp/diagnostics.cc
        tools/sgl/lsp/semantic_tokens.cc
        tools/sgl/lsp/inlay_hints.cc
        tools/sgl/lsp/navigation.cc
        tools/sgl/lsp/symbols.cc
        tools/sgl/lsp/run_tests.cc
        tools/sgl/lsp/server.hh
        tools/sgl/lsp/server.cc
        # the tests of the language server, both halves, and of the commands; `sgl` carries them as a nexus binary of kind `tests`
        tools/sgl/lsp/tests/lsp-test-support.hh
        tools/sgl/lsp/tests/protocol-test.cc
        tools/sgl/lsp/tests/server-test.cc
        tools/sgl/lsp/tests/language-server-test.cc
        tools/sgl/lsp/tests/language-server-benchmark.cc
        tools/sgl/tests/module-scan-test.cc
    )
    # The language server's tests are compiled in either way, but run only where this build runs ours:
    # as a subdirectory of another project (SC_BUILD_TESTS off) `sgl` is a tool, and that project's test runs must not reach it.
    if(SC_BUILD_TESTS)
        sc_nexus_binary(sgl KINDS tool tests)
    else()
        sc_nexus_binary(sgl KINDS tool)
    endif()
    # `sgl version` names the commit the binary was built from, so the stamp is rewritten on every build;
    # an unchanged commit and tree leave its text, and so the binary, as they were.
    set(_sgl_build_stamp "${CMAKE_CURRENT_BINARY_DIR}/generated/sgl_build_stamp.cc")
    add_custom_target(sgl-build-stamp
        COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}" "-DOUTPUT=${_sgl_build_stamp}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/tools/sgl/build_stamp.cmake"
        BYPRODUCTS "${_sgl_build_stamp}"
        COMMENT "Stamping sgl with its commit"
        VERBATIM)
    target_sources(sgl PRIVATE "${_sgl_build_stamp}")
    target_include_directories(sgl PRIVATE tools/sgl)
    add_dependencies(sgl sgl-build-stamp)
    # babel-data writes `describe`'s JSON; the tool may take it, and the library must not.
    target_link_libraries(sgl PRIVATE shaped-graphics-language sgl-lsp-protocol babel-data nexus)
    sc_target_source_paths(sgl PRIVATE
        SGL_SAMPLES_DIR tests/samples
        SGL_PRELUDE_DIR prelude
        SGL_LSP_TEST_MODULES_DIR tools/sgl/lsp/tests/modules
        SGL_LSP_TEST_CLEAN_MODULES_DIR tools/sgl/lsp/tests/clean-modules
        SGL_LSP_SV_SHADERS_DIR ../shaped-viewer/shaders
        SGL_LSP_SR_MODULES_DIR ../shaped-rendering/shaders/modules)
endif()

# Test executable
if(SC_BUILD_TESTS)
    add_executable(shaped-graphics-language-test
        tests/main.cc

        tests/lines/line-tree-test.cc

        tests/tokens/tokenizer-test.cc

        tests/groups/grouper-test.cc

        tests/forms/form-parser-test.cc

        tests/ast/ast-test-support.hh
        tests/ast/declaration-test.cc
        tests/ast/expression-test.cc
        tests/ast/member-test.cc
        tests/ast/statement-test.cc

        tests/builtins/registry-test.cc
        tests/builtins/transcendental-accuracy-test.cc

        tests/check/check-test-support.hh
        tests/check/autodiff-fuzz-test.cc
        tests/check/autodiff-rules-test.cc
        tests/corpus/corpus-test.cc
        tests/check/array-check-test.cc
        tests/check/module-check-test.cc
        tests/check/primitive-stage-check-test.cc
        tests/check/prelude-profile-test.cc
        tests/check/checked-prelude-test.cc
        tests/check/binding-check-test.cc
        tests/check/texture-check-test.cc
        tests/check/uniformity-check-test.cc
        tests/check/subgroup-check-test.cc
        tests/check/image-check-test.cc
        tests/check/case-check-test.cc
        tests/check/source-name-check-test.cc
        tests/check/footprint-check-test.cc
        tests/check/control-flow-check-test.cc
        tests/check/cube-test.cc
        tests/check/stage-check-test.cc
        tests/check/feature-check-test.cc
        tests/check/declaration-check-test.cc
        tests/check/pipeline-check-test.cc
        tests/check/mesh-stage-check-test.cc
        tests/check/raytracing-pipeline-check-test.cc
        tests/check/query-check-test.cc
        tests/check/enum-check-test.cc
        tests/check/struct-case-check-test.cc
        tests/check/expression-check-test.cc
        tests/check/test-check-test.cc
        tests/check/source-flat-test-support.hh

        tests/interpret/autodiff-buffer-test.cc
        tests/interpret/autodiff-texture-test.cc
        tests/interpret/bounds-test.cc
        tests/interpret/check-run-test.cc
        tests/interpret/atomic-wrap-test.cc
        tests/interpret/driver-bindings-test.cc
        tests/interpret/driver-test-support.hh
        tests/interpret/emulated-scenes.hh
        tests/interpret/emulated-trace-test.cc
        tests/interpret/query-test.cc
        tests/interpret/tessellation-test.cc
        tests/interpret/expect-test.cc
        tests/interpret/interpret-test.cc
        tests/interpret/run-tests-test.cc
        tests/interpret/texture-interpret-test.cc
        tests/interpret/message-test.cc

        tests/legalize/flat-test-support.hh
        tests/legalize/random-program.hh
        tests/legalize/random-program.cc
        tests/legalize/differential-test.cc
        tests/legalize/legalize-rules-test.cc
        tests/legalize/guard-test.cc
        tests/legalize/short-long-division-guard-test.cc
        tests/legalize/inclusive-range-test.cc
        tests/legalize/power-test.cc
        tests/legalize/power-forms-test.cc
        tests/legalize/remainder-forms-test.cc
        tests/legalize/selected-array-test.cc
        tests/legalize/buffer-guard-test.cc
        tests/legalize/workgroup-guard-test.cc

        tests/emit/emit-test-support.hh
        tests/emit/core-emit-test.cc
        tests/emit/cube-emit-test.cc
        tests/emit/emit-test.cc
        tests/emit/indexed-array-emit-test.cc
        tests/emit/array-emit-test.cc
        tests/emit/unroll-emit-test.cc
        tests/emit/signed-wrap-emit-test.cc
        tests/emit/primitive-stage-emit-test.cc
        tests/emit/mesh-stage-emit-test.cc
        tests/emit/geometry-polyfill-emit-test.cc
        tests/emit/tessellation-polyfill-emit-test.cc
        tests/emit/mesh-polyfill-emit-test.cc
        tests/emit/buffer-emit-test.cc
        tests/emit/constants-buffer-emit-test.cc
        tests/emit/bytes-emit-test.cc
        tests/emit/texture-emit-test.cc
        tests/emit/auto-workgroup-test.cc
        tests/emit/compute-emit-test.cc
        tests/emit/shader-model-emit-test.cc
        tests/emit/draw-start-emit-test.cc
        tests/emit/acceleration-addresses-emit-test.cc
        tests/emit/subgroup-emit-test.cc
        tests/emit/image-emit-test.cc
        tests/emit/case-emit-test.cc
        tests/emit/enum-emit-test.cc
        tests/emit/raytracing-emit-test.cc
        tests/emit/recompute-emit-test.cc
        tests/emit/msl-raytracing-emit-test.cc
        tests/emit/layout-emit-test.cc
        tests/emit/swizzle-emit-test.cc
        tests/emit/vector-emit-test.cc
        tests/emit/logical-emit-test.cc
        tests/emit/loop-sum-emit-test.cc
        tests/emit/sixteen-bit-emit-test.cc
        tests/emit/sixty-four-bit-emit-test.cc
        tests/emit/double-maths-emit-test.cc
        tests/emit/reciprocal-emit-test.cc
        tests/emit/float-scope-emit-test.cc
        tests/emit/int-compare-emit-test.cc
        tests/emit/native-debug-support.hh
        tests/emit/native-debug-variables-test.cc
        tests/emit/native-line-table-test.cc
        tests/emit/spirv-emit-test.cc
        tests/ir/branch-ir-test.cc
        tests/ir/container-ir-test.cc
        tests/ir/debug-ir-test.cc
        tests/ir/discard-form-ir-test.cc
        tests/ir/ir-test-support.hh
        tests/ir/optimize-ir-test.cc
        tests/ir/passes-ir-test.cc
        tests/ir/ray-query-flags-ir-test.cc
        tests/ir/ray-query-loads-ir-test.cc
        tests/ir/recompute-ir-test.cc
        tests/ir/signature-ir-test.cc
        tests/ir/sweep-ir-test.cc
        tests/ir/tables-ir-test.cc
        tests/ir/verify-ir-test.cc
        tests/emit/matrix-arithmetic-emit-test.cc
        tests/emit/matrix-order-emit-test.cc
        tests/emit/line-mapping-emit-test.cc
        tests/emit/debug-emit-test.cc
        tests/emit/vertex-pipeline-atomics-emit-test.cc
        tests/emit/early-depth-emit-test.cc
        tests/emit/native-buffer-load-emit-test.cc
        tests/emit/clip-distances-emit-test.cc
        tests/emit/invariant-emit-test.cc

        tests/driver/classify-test.cc
        tests/driver/references-test.cc
        tests/driver/format-test.cc
        tests/driver/outline-test.cc
        tests/driver/module-manifest-test.cc
        tests/driver/dependencies-test.cc
        tests/driver/compile-to-text-test.cc
        tests/driver/link-test.cc
        tests/driver/compile-profile-test.cc
        tests/driver/options-test.cc
        tests/driver/float-guarantee-test.cc
        tests/driver/constant-folding-test.cc
        tests/driver/compile-target-test.cc
        tests/driver/target-text-test.cc
        tests/driver/target-type-test.cc
        tests/driver/target-layout-test.cc
        tests/driver/describe-test.cc
        tests/driver/callable-section-test.cc
        tests/driver/file-sampler-order-test.cc
        tests/driver/first-program-layer-test.cc
        tests/driver/entry-interface-test.cc
        tests/driver/source-differential-test.cc
        tests/driver/test-source-test.cc

        tests/spec/spec-examples-test.cc

        tests/samples/helpers-sample-test.cc
        tests/samples/matrices-sample-test.cc
        tests/samples/samples-test.cc
    )
    # The binary takes 14 s on relwithdebinfo, two minutes on Debug and over five on a Debug CI runner, and a minute on
    # wasm's one thread, so the slow builds get room rather than a margin they outgrow with the next test.
    if(CMAKE_BUILD_TYPE STREQUAL "Debug")
        sc_nexus_binary(shaped-graphics-language-test KINDS tests TIMEOUT 900)
    elseif(EMSCRIPTEN)
        sc_nexus_binary(shaped-graphics-language-test KINDS tests TIMEOUT 180)
    else()
        sc_nexus_binary(shaped-graphics-language-test KINDS tests)
    endif()

    # The spec's `sgl` fences are test input, read from the source tree so an edited example needs no reconfigure.
    sc_target_source_paths(shaped-graphics-language-test
        PRIVATE
        SGL_SPEC_DIR docs/spec
        SGL_SAMPLES_DIR tests/samples
        # the corpus is walked when the test runs, so a new file needs no entry here
        SGL_CORPUS_DIR tests/corpus
        SGL_PRELUDE_DIR prelude
        # sg's metal ray-tracing shaders, whose MSL text is checked here on every box, while only a Mac runs them
        SGL_SG_SHADERS_DIR ../shaped-graphics/tests/shaders/sgl
        SGL_SR_SHADERS_DIR ../shaped-rendering/shaders
        # shaped-viewer's package entries and their modules, whose sets of modules a measurement compares
        SGL_SV_SHADERS_DIR ../shaped-viewer/shaders
        SGL_SV_TEST_SHADERS_DIR ../shaped-viewer/tests/shaders)

    target_link_libraries(shaped-graphics-language-test
        PRIVATE
        shaped-graphics-language
        nexus
        # what a test loads or writes beside SGL: a Chrome trace today, textures later
        babel-serializer
    )

    # Browser test runner (Emscripten only); no-op natively.
    sc_add_nexus_web_runner(shaped-graphics-language-test)
endif()

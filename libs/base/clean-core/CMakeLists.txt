cmake_minimum_required(VERSION 3.28)
project(clean-core LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# dependencies
# - mimalloc (private, SC_MIMALLOC=ON only): backs the default general memory resource; see
#   src/clean-core/memory/mimalloc_resource.cc. Header stays private to that .cc.
#   SC_MIMALLOC=OFF compiles memory/system_resource.cc instead and links no mimalloc at all.
# - xxhash (private): backs cc::hash128 (XXH3 128-bit); see
#   src/clean-core/bytes/hash128.cc. Header stays private to that .cc.
# - blake3 (private): backs cc::blake3 / cc::hash256 (the cryptographic hash); see
#   src/clean-core/bytes/blake3.cc. Header stays private to that .cc.
# - zstd, lz4, zlib (private): the three algorithms behind cc::compress / cc::decompress; see
#   src/clean-core/bytes/impl/. Each header stays private to its own backend .cc.

# Define the library and its sources
add_library(clean-core
    src/clean-core/common/assert.cc
    src/clean-core/common/hash.cc
    src/clean-core/common/time.cc

    src/clean-core/bytes/hash128.cc
    src/clean-core/bytes/hash256.cc
    src/clean-core/bytes/blake3.cc
    src/clean-core/bytes/compression.cc
    src/clean-core/bytes/compression_stream.cc
    src/clean-core/bytes/impl/zstd_backend.cc
    src/clean-core/bytes/impl/lz4_backend.cc
    src/clean-core/bytes/impl/deflate_backend.cc

    src/clean-core/platform/native.cc
    src/clean-core/platform/console.cc
    src/clean-core/platform/environment.cc
    src/clean-core/platform/file_access.cc
    src/clean-core/platform/file_path.cc
    src/clean-core/platform/stack_capture.cc
    src/clean-core/platform/stacktrace.cc
    src/clean-core/platform/module_table.cc
    src/clean-core/platform/source_location.cc
    src/clean-core/platform/symbolize.cc
    src/clean-core/platform/impl/text_file.cc
    src/clean-core/platform/impl/wasm_frames.cc
    src/clean-core/platform/system_info.cc
    src/clean-core/platform/cpu_features.cc
    src/clean-core/platform/impl/cpuid.cc
    src/clean-core/platform/system_identifier.cc
    src/clean-core/platform/resource_limits.cc
    src/clean-core/platform/system_metrics.cc
    src/clean-core/platform/process_metrics.cc
    src/clean-core/platform/storage_devices.cc
    src/clean-core/platform/network_devices.cc
    src/clean-core/platform/resource_snapshot.cc
    src/clean-core/memory/allocation.cc
    src/clean-core/memory/large_allocations.cc
    src/clean-core/memory/node_allocation.cc
    src/clean-core/memory/range_allocator.cc
    src/clean-core/error/result.cc
    src/clean-core/record/domain.cc
    src/clean-core/record/chunk.cc
    src/clean-core/record/chunk_pool.cc
    src/clean-core/record/writer.cc
    src/clean-core/record/event_view.cc
    src/clean-core/record/system.cc
    src/clean-core/record/recording.cc
    src/clean-core/record/compaction.cc
    src/clean-core/record/pinned_value.cc
    src/clean-core/record/value.cc
    src/clean-core/record/log.cc
    src/clean-core/record/console_listener.cc
    src/clean-core/record/quantity_format.cc
    src/clean-core/record/stamp.cc
    src/clean-core/record/impl/serialized_format.cc
    src/clean-core/record/serialize.cc
    src/clean-core/record/crash_dump.cc
    src/clean-core/record/thread_scopes.cc
    src/clean-core/record/trace.cc
    src/clean-core/record/ambient.cc
    src/clean-core/record/async_scope.cc
    src/clean-core/record/sampling.cc
    src/clean-core/record/overhead.cc
    src/clean-core/record/hot_functions.cc
    src/clean-core/record/splicing_listener.cc
    src/clean-core/error/crash_handler.cc
    src/clean-core/error/impl/posix_thread_stacks.cc
    src/clean-core/error/impl/signal_stack.cc
    src/clean-core/string/to_string.cc
    src/clean-core/string/from_string.cc
    src/clean-core/string/format.cc
    src/clean-core/string/print.cc
    src/clean-core/string/string.cc
    src/clean-core/string/string_view.cc
    src/clean-core/string/conversion.cc
    src/clean-core/string/glob.cc
    src/clean-core/string/uri.cc
    src/clean-core/string/interned_string.cc
    src/clean-core/container/vector.cc
    src/clean-core/container/byte_stream_builder.cc
    src/clean-core/container/key_value_cache.cc
    src/clean-core/thread/thread.cc
    src/clean-core/thread/native_thread.cc
    src/clean-core/thread/threaded_actor.cc
    src/clean-core/thread/thread_pump.cc
    src/clean-core/thread/async_parker.cc
    src/clean-core/thread/async.cc
    src/clean-core/thread/async_ambient.cc
    src/clean-core/thread/async_thread_pool.cc
    src/clean-core/thread/async_parallel_for.cc
    src/clean-core/thread/thread_bound_scheduler.cc
    src/clean-core/thread/async_mutex.cc
    src/clean-core/thread/async_backlog.cc
    src/clean-core/streams/span_stream.cc
    src/clean-core/streams/growing_stream.cc
    src/clean-core/streams/file_stream.cc
    src/clean-core/streams/impl/native_file.cc
)

# Public headers live co-located in src/ for better editor experience.
# FILE_SET models the public API explicitly (install/export, IDEs, etc.).
target_sources(clean-core
    PUBLIC
    FILE_SET public_headers
    TYPE HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
    FILES
    src/clean-core/fwd.hh

    src/clean-core/common/macros.hh
    src/clean-core/common/utility.hh
    src/clean-core/common/traits.hh
    src/clean-core/common/range_traits.hh
    src/clean-core/common/compare.hh
    src/clean-core/common/enum_traits.hh
    src/clean-core/common/flags.hh
    src/clean-core/common/hash.hh
    src/clean-core/common/endian.hh
    src/clean-core/common/assert.hh
    src/clean-core/common/time.hh
    src/clean-core/common/log.hh
    src/clean-core/common/profiling.hh
    src/clean-core/common/impl/small_size_type.hh
    src/clean-core/common/assert-handler.hh
    src/clean-core/common/assertf.hh
    src/clean-core/common/asserts.hh

    src/clean-core/bytes/hash128.hh
    src/clean-core/bytes/hash256.hh
    src/clean-core/bytes/blake3.hh
    src/clean-core/bytes/compression.hh
    src/clean-core/bytes/compression_dictionary.hh
    src/clean-core/bytes/compression_stream.hh
    src/clean-core/bytes/impl/compression_backend.hh

    src/clean-core/platform/native.hh
    src/clean-core/platform/console.hh
    src/clean-core/platform/environment.hh
    src/clean-core/platform/file_path.hh
    src/clean-core/platform/source_location.hh
    src/clean-core/platform/stacktrace.hh
    src/clean-core/platform/leak_annotations.hh
    src/clean-core/platform/stack_capture.hh
    src/clean-core/platform/module_table.hh
    src/clean-core/platform/symbolize.hh
    src/clean-core/platform/impl/text_file.hh
    src/clean-core/platform/impl/wasm_frames.hh
    src/clean-core/platform/system_info.hh
    src/clean-core/platform/cpu_features.hh
    src/clean-core/platform/impl/cpuid.hh
    src/clean-core/platform/system_identifier.hh
    src/clean-core/platform/resource_limits.hh
    src/clean-core/platform/system_metrics.hh
    src/clean-core/platform/process_metrics.hh
    src/clean-core/platform/storage_devices.hh
    src/clean-core/platform/network_devices.hh
    src/clean-core/platform/resource_snapshot.hh
    src/clean-core/platform/win32_sanitized.hh
    src/clean-core/platform/intrinsics.hh

    src/clean-core/math/bit.hh
    src/clean-core/math/float.hh
    src/clean-core/math/random.hh
    src/clean-core/math/wide_arith.hh

    src/clean-core/memory/allocation.hh
    src/clean-core/memory/large_allocations.hh
    src/clean-core/memory/node_allocation.hh
    src/clean-core/memory/range_allocator.hh
    src/clean-core/memory/unique_ptr.hh
    src/clean-core/memory/impl/object_lifetime_util.hh

    src/clean-core/container/array.hh
    src/clean-core/container/fixed_array.hh
    src/clean-core/container/unique_array.hh
    src/clean-core/container/vector.hh
    src/clean-core/container/fixed_vector.hh
    src/clean-core/container/unique_vector.hh
    src/clean-core/container/map.hh
    src/clean-core/container/set.hh
    src/clean-core/container/key_value_cache.hh
    src/clean-core/container/byte_stream_builder.hh
    src/clean-core/container/ringbuffer.hh
    src/clean-core/container/fixed_ringbuffer.hh
    src/clean-core/container/bitset.hh
    src/clean-core/container/fixed_bitset.hh
    src/clean-core/container/disjoint_set.hh
    src/clean-core/container/pair.hh
    src/clean-core/container/tuple.hh
    src/clean-core/container/variant.hh
    src/clean-core/container/span.hh
    src/clean-core/container/strided_span.hh
    src/clean-core/container/pinned_data.hh
    src/clean-core/container/impl/allocating_container.hh
    src/clean-core/container/impl/ringbuffer_container.hh
    src/clean-core/container/impl/bitset_container.hh

    src/clean-core/sequence/sequence.hh
    src/clean-core/sequence/iterator_ranges.hh
    src/clean-core/sequence/source.hh
    src/clean-core/sequence/impl/adaptors.hh
    src/clean-core/sequence/impl/call.hh
    src/clean-core/sequence/impl/combinators.hh
    src/clean-core/sequence/impl/factories.hh
    src/clean-core/sequence/impl/format.hh
    src/clean-core/sequence/impl/windows.hh

    src/clean-core/algorithm/index_swap_range.hh
    src/clean-core/algorithm/permutation.hh
    src/clean-core/algorithm/search.hh
    src/clean-core/algorithm/sort.hh
    src/clean-core/algorithm/sort_async.hh
    src/clean-core/algorithm/impl/sort_impl.hh

    src/clean-core/string/string.hh
    src/clean-core/string/string_view.hh
    src/clean-core/string/char_predicates.hh
    src/clean-core/string/to_string.hh
    src/clean-core/string/from_string.hh
    src/clean-core/string/to_debug_string.hh
    src/clean-core/string/impl/format_spec.hh
    src/clean-core/string/impl/format_backend.hh
    src/clean-core/string/formatter.hh
    src/clean-core/string/format.hh
    src/clean-core/string/print.hh
    src/clean-core/string/conversion.hh
    src/clean-core/string/glob.hh
    src/clean-core/string/uri.hh
    src/clean-core/string/interned_string.hh

    src/clean-core/function/function_ref.hh
    src/clean-core/function/unique_function.hh

    src/clean-core/error/result.hh
    src/clean-core/error/optional.hh
    src/clean-core/error/crash_handler.hh
    src/clean-core/error/impl/posix_thread_stacks.hh
    src/clean-core/error/impl/signal_stack.hh

    src/clean-core/record/domain_fwd.hh
    src/clean-core/record/fwd.hh
    src/clean-core/record/desc.hh
    src/clean-core/record/domain.hh
    src/clean-core/record/chunk.hh
    src/clean-core/record/chunk_pool.hh
    src/clean-core/record/impl/thread_state.hh
    src/clean-core/record/impl/writer_tls.hh
    src/clean-core/record/impl/system_state.hh
    src/clean-core/record/writer.hh
    src/clean-core/record/event_view.hh
    src/clean-core/record/listener.hh
    src/clean-core/record/system.hh
    src/clean-core/record/record.hh
    src/clean-core/record/recording.hh
    src/clean-core/record/pinned_value.hh
    src/clean-core/record/value.hh
    src/clean-core/record/stat.hh
    src/clean-core/record/quantity_format.hh
    src/clean-core/record/stamp.hh
    src/clean-core/record/log.hh
    src/clean-core/record/scope.hh
    src/clean-core/record/console_listener.hh
    src/clean-core/record/impl/serialized_format.hh
    src/clean-core/record/impl/block_builder.hh
    src/clean-core/record/serialize.hh
    src/clean-core/record/hot_functions.hh
    src/clean-core/record/splicing_listener.hh
    src/clean-core/record/crash_dump.hh
    src/clean-core/record/thread_scopes.hh
    src/clean-core/record/impl/published_blocks.hh
    src/clean-core/record/trace.hh
    src/clean-core/record/impl/ambient_hook.hh
    src/clean-core/record/async_scope.hh
    src/clean-core/record/sampling.hh
    src/clean-core/record/overhead.hh

    src/clean-core/thread/atomic.hh
    src/clean-core/thread/mutex.hh
    src/clean-core/thread/thread.hh
    src/clean-core/thread/native_thread.hh
    src/clean-core/thread/thread_pump.hh
    src/clean-core/thread/threaded_actor.hh
    src/clean-core/thread/async_node.hh
    src/clean-core/thread/async.hh
    src/clean-core/thread/async_ambient.hh
    src/clean-core/thread/async_thread_pool.hh
    src/clean-core/thread/async_parallel_for.hh
    src/clean-core/thread/thread_bound_scheduler.hh
    src/clean-core/thread/async_mutex.hh
    src/clean-core/thread/async_backlog.hh

    src/clean-core/streams/stream_flush.hh
    src/clean-core/streams/stream.hh
    src/clean-core/streams/span_stream.hh
    src/clean-core/streams/growing_stream.hh
    src/clean-core/streams/file_stream.hh
    src/clean-core/streams/impl/stream.hh
    src/clean-core/streams/impl/native_file.hh
)

# Libraries should not set a global C++ standard here.
# Instead, declare a minimum on the target so parents stay in control.
# Require at least C++23 for this target; the final -std is chosen by the top-level project.
target_compile_features(clean-core
    PUBLIC
    cxx_std_23
)

# Expose "src" so '#include <clean-core/dummy.hh>' works for consumers.
# The generated build_config.hh sits beside it, one directory per configuration, since CC_DEBUG and its siblings differ by config.
# Both are the build tree's: an installed clean-core has src/ and the header under one include/ (tools/cmake/Install.cmake).
set(_cc_generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/$<CONFIG>")
target_include_directories(clean-core
    PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>"
    "$<BUILD_INTERFACE:${_cc_generated_dir}>"
)

# SC_MIMALLOC is the root CMakeLists' option, defaulted here for a standalone add_subdirectory() consumer that has no
# root of ours — see SC_THREADS below for why this is a fallback default rather than a second option().
if(NOT DEFINED SC_MIMALLOC)
    set(SC_MIMALLOC ON)
endif()

# mimalloc_resource.cc defines cc::default_memory_resource, so it is compiled only when it is the default.
# With it out, allocation.cc points the default at cc::system_memory_resource instead — one definition either way.
if(SC_MIMALLOC)
    target_sources(clean-core PRIVATE src/clean-core/memory/mimalloc_resource.cc)
endif()

# xxhash backs cc::hash128; blake3 backs cc::blake3; mimalloc backs the default memory resource where it is enabled.
# PRIVATE: only mimalloc_resource.cc / hash128.cc / blake3.cc include the respective headers;
# CMake still propagates the static libs to consumers' final link.
target_link_libraries(clean-core PRIVATE xxhash blake3 zstd lz4 zlib)
if(SC_MIMALLOC)
    target_link_libraries(clean-core PRIVATE mimalloc)
endif()

# pthread_create / pthread_setname_np (cc::native_thread, cc::set_current_thread_name) need the
# platform threads library on POSIX; a no-op on Windows. PUBLIC so consumers link it transitively.
find_package(Threads REQUIRED)
target_link_libraries(clean-core PUBLIC Threads::Threads)

# The repo-wide build flags — x86-64 level, floating-point contraction, sanitizers, coverage, PGO, wasm threads.
# PUBLIC so a project adding shaped-core with add_subdirectory compiles with them too; tools/cmake/BuildConfig.cmake says why it is a target.
# The build tree's interface only: an installed clean-core exports no compile or link option.
# What of the configuration is ABI reaches every consumer through build_config.hh instead.
# The root CMakeLists defines it; a consumer adding clean-core alone gets none.
if(TARGET shaped-core::build-config)
    target_link_libraries(clean-core PUBLIC $<BUILD_INTERFACE:shaped-core::build-config>)
endif()

# The CPU feature query is compiled at the x86-64 baseline, so a library can ask it on a CPU below SC_X64_LEVEL and fail cleanly.
# At the build's level the compiler spends AVX even there, e.g. on zeroing the cc::cpu_features it returns.
# Its two files define no inline function another TU emits too, so the linker cannot swap in a copy compiled above the baseline.
# cl.exe has no spelling below its x64 default to override /arch:AVX2 with, so this holds for clang and GCC only.
if(SC_ARCH_X64 AND NOT EMSCRIPTEN)
    if(CMAKE_CXX_COMPILER_ID MATCHES "Clang" AND MSVC)
        set(_cc_baseline "/clang:-march=x86-64")
    elseif(CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        set(_cc_baseline "-march=x86-64")
    endif()
    if(DEFINED _cc_baseline)
        set_source_files_properties(src/clean-core/platform/cpu_features.cc src/clean-core/platform/impl/cpuid.cc
            TARGET_DIRECTORY clean-core PROPERTIES COMPILE_OPTIONS "${_cc_baseline}")
    endif()
endif()

# timeBeginPeriod / timeEndPeriod (cc::scoped_scheduler_tick) live in winmm, which is not part of the default
# Windows link set. Private: nothing in our headers names it.
if(WIN32)
    target_link_libraries(clean-core PRIVATE winmm)
endif()

# RegGetValueA (the OS build number cc::system_info reports) lives in advapi32, which is likewise not default.
# GetAdaptersAddresses (the hardware addresses cc::system_identifier reports) lives in iphlpapi.
if(WIN32)
    target_link_libraries(clean-core PRIVATE advapi32 iphlpapi psapi)
endif()

# Enable conforming preprocessor for MSVC
target_compile_options(clean-core
    PUBLIC
    $<$<CXX_COMPILER_ID:MSVC>:/Zc:preprocessor>
)

# SC_THREADS is the root CMakeLists' option. Default it for a standalone add_subdirectory() consumer that
# has no root of ours: undefined, the generator expression below reads as OFF and would silently force a
# single-threaded build. option() would also do, but this says "fallback default", not "second declaration".
if(NOT DEFINED SC_THREADS)
    set(SC_THREADS ON)
endif()

# SC_SOURCE_SITES is the root CMakeLists' option, defaulted the same way for a standalone consumer.
if(NOT DEFINED SC_SOURCE_SITES)
    set(SC_SOURCE_SITES FULL)
endif()

# SC_ASYNC_AMBIENT_TRACE is the root CMakeLists' option, defaulted the same way; async_ambient.hh turns it into CC_ASYNC_AMBIENT_TRACE.
if(NOT DEFINED SC_ASYNC_AMBIENT_TRACE)
    set(SC_ASYNC_AMBIENT_TRACE OFF)
endif()

# The build configuration macros macros.hh derives from, collected here and written into build_config.hh at the end of this file.
# macros.hh owns the outputs (CC_ASSERT_ENABLED, CC_HAS_THREADS) and includes the header first.
# They must agree between clean-core and everything including it: consumers branch on them, and CC_SINGLE_THREADED
# changes struct layout (node_allocation's slab header), as SC_SOURCE_SITES changes cc::source_location's.
# A header rather than PUBLIC definitions, because a header carries that agreement into an installed clean-core too.
# Each entry is `NAME VALUE`; the configuration's own name is a generator expression, written per configuration.
set(_cc_config_defines "")
if(NOT SC_THREADS)
    list(APPEND _cc_config_defines "CC_SINGLE_THREADED 1")
endif()
if(NOT SC_MIMALLOC)
    list(APPEND _cc_config_defines "CC_NO_MIMALLOC 1")
endif()
if(SC_FRAME_POINTERS)
    list(APPEND _cc_config_defines "CC_FRAME_POINTERS 1")
endif()
if(SC_SOURCE_SITES STREQUAL "OPAQUE")
    list(APPEND _cc_config_defines "CC_SOURCE_SITES_OPAQUE 1")
elseif(SC_SOURCE_SITES STREQUAL "OFF")
    list(APPEND _cc_config_defines "CC_SOURCE_SITES_OFF 1")
endif()
if(SC_ASYNC_AMBIENT_TRACE)
    list(APPEND _cc_config_defines "CC_ASYNC_AMBIENT_TRACE_REQUESTED 1")
endif()

# Detect and link the correct library for std::stacktrace support.
# This is a link probe, so it is the authoritative answer and it publishes that answer as CC_HAS_STACKTRACE.
# stacktrace.hh can only ask __has_include, which proves the header exists and not that anything implements it —
# a libstdc++ shipped without libstdc++exp has <stacktrace> and none of its symbols, and that combination links
# only because the header believed itself. When the probe finds nothing (WASI ships no such header at all) this is
# not fatal: the header falls back to an empty stub. Only the GCC paths need a link library.
# In build_config.hh because consumers include stacktrace.hh and must reach the same verdict.
# Emscripten and Apple are decided before the probe and against it: neither ships a <stacktrace> that links, but both
# still produce frames through cc::capture_stack and names through cc::symbolizer -- which the stub cannot.
# platform/stacktrace.cc is that backend.
if(EMSCRIPTEN OR APPLE)
    message(STATUS "[clean-core] std::stacktrace unavailable - using clean-core's own capture-and-symbolize backend")
    list(APPEND _cc_config_defines "CC_HAS_STACKTRACE 1")
else()

include(DetectStacktraceLib)
cc_detect_stacktrace_link(_CC_STACKTRACE_LIB)

if(_CC_STACKTRACE_LIB STREQUAL "NOTFOUND")
    message(STATUS "[clean-core] std::stacktrace unavailable — building with the empty stacktrace stub")
    list(APPEND _cc_config_defines "CC_HAS_STACKTRACE 0")
else()
    list(APPEND _cc_config_defines "CC_HAS_STACKTRACE 1")

    if(NOT _CC_STACKTRACE_LIB STREQUAL "")
        target_link_libraries(clean-core PRIVATE ${_CC_STACKTRACE_LIB})
    endif()
endif()

endif() # EMSCRIPTEN

# DbgHelp backs the crash handler's per-thread stack walk (crash_handler.cc). std::stacktrace only ever
# captures the calling thread, so reporting the OTHER threads — the ones that matter in a deadlock — needs
# StackWalk64. Windows-only and PRIVATE: nothing in clean-core's API exposes it.
if(WIN32)
    target_link_libraries(clean-core PRIVATE dbghelp)
endif()

# Detect and use the fastest available linker (mold > lld > system default)
include(DetectLinker)
cc_detect_linker(_CC_LINKER)

# The build tree's choice only: an installed clean-core leaves the linker to its consumer.
if(NOT _CC_LINKER STREQUAL "" AND NOT _CC_LINKER STREQUAL "msvc" AND NOT _CC_LINKER STREQUAL "wasm-ld")
    target_link_options(clean-core PUBLIC $<BUILD_INTERFACE:-fuse-ld=${_CC_LINKER}>)
endif()

# What of the repo-wide build is ABI: tools/cmake/Simd.cmake's level and Emscripten.cmake's frame verdict.
# A consumer adding clean-core alone runs neither, and its header names neither.
if(DEFINED SC_X64_LEVEL_NUMBER)
    list(APPEND _cc_config_defines "CC_X64_LEVEL ${SC_X64_LEVEL_NUMBER}")
    if(SC_X64_AVX)
        list(APPEND _cc_config_defines "CC_X64_AVX 1")
    endif()
    if(SC_X64_ADX)
        list(APPEND _cc_config_defines "CC_X64_ADX 1")
    endif()
endif()
if(DEFINED SC_WASM_KEEPS_FRAME_STRUCTURE)
    list(APPEND _cc_config_defines "CC_WASM_KEEPS_FRAME_STRUCTURE ${SC_WASM_KEEPS_FRAME_STRUCTURE}")
endif()

# build_config.hh, one per configuration: a multi-config generator builds several from one configure.
set(_cc_build_config "#pragma once\n\n")
string(APPEND _cc_build_config "// Generated by clean-core's CMakeLists from the configuration clean-core was built in. Do not edit.\n")
string(APPEND _cc_build_config "// Every setting clean-core and the code including it must agree on; common/macros.hh includes it first.\n\n")
string(APPEND _cc_build_config "$<$<CONFIG:Debug>:#define CC_DEBUG 1\n>")
string(APPEND _cc_build_config "$<$<CONFIG:Release>:#define CC_RELEASE 1\n>")
string(APPEND _cc_build_config "$<$<CONFIG:RelWithDebInfo>:#define CC_RELWITHDEBINFO 1\n>")
foreach(_cc_define IN LISTS _cc_config_defines)
    string(APPEND _cc_build_config "#define ${_cc_define}\n")
endforeach()
file(GENERATE OUTPUT "${_cc_generated_dir}/clean-core/build_config.hh" CONTENT "${_cc_build_config}")

# Test executable
if(SC_BUILD_TESTS)
    add_executable(clean-core-test
        tests/main.cc

        tests/benchmarks/string-hash-bench.cc
        tests/benchmarks/hash-benchmark.cc
        tests/benchmarks/allocation-benchmark.cc
        tests/benchmarks/async/async-benchmark.cc
        tests/benchmarks/async/born-ready-benchmark.cc
        tests/benchmarks/async/pool-benchmark.cc
        tests/benchmarks/async/parallel-for-benchmark.cc
        tests/benchmarks/async/grain-benchmark.cc
        tests/benchmarks/async/home-benchmark.cc
        tests/benchmarks/node-allocation-design-benchmark.cc
        tests/benchmarks/node-allocation-design-refill.cc
        tests/benchmarks/file-stream-benchmark.cc
        tests/benchmarks/sort-benchmark.cc
        tests/benchmarks/compression-benchmark.cc
        tests/benchmarks/record-open-event-benchmark.cc
        tests/benchmarks/record-scope-cost-benchmark.cc

        # tests grouped by topic, mirroring src/clean-core/
        tests/common/assert-test.cc
        tests/common/compare-test.cc
        tests/common/flags-test.cc
        tests/common/hash-test.cc
        tests/common/hash-types-test.cc
        tests/common/endian-test.cc
        tests/common/invocable-test.cc
        tests/common/macros-test.cc
        tests/common/utility-test.cc
        tests/common/time-test.cc

        tests/bytes/hash128-test.cc
        tests/bytes/hash256-test.cc
        tests/bytes/blake3-test.cc
        tests/bytes/compression-test.cc
        tests/bytes/compression-stream-test.cc

        tests/platform/console-test.cc
        tests/platform/environment-test.cc
        tests/platform/file_access-test.cc
        tests/platform/file_path-test.cc
        tests/platform/native-test.cc
        tests/platform/stack-capture-test.cc
        tests/platform/wasm-frames-test.cc
        tests/platform/stacktrace-test.cc
        tests/platform/symbolize-test.cc
        tests/platform/source_location-test.cc
        tests/platform/system_info-test.cc
        tests/platform/cpu_features-test.cc
        tests/platform/system_identifier-test.cc
        tests/platform/resource_limits-test.cc
        tests/platform/system_metrics-test.cc
        tests/platform/process_metrics-test.cc
        tests/platform/storage_devices-test.cc
        tests/platform/network_devices-test.cc
        tests/platform/resource_snapshot-test.cc

        tests/algorithm/sort-test.cc
        tests/algorithm/select-test.cc
        tests/algorithm/search-test.cc
        tests/algorithm/permutation-test.cc
        tests/algorithm/sort-async-test.cc

        tests/math/bit-test.cc
        tests/math/float-test.cc
        tests/math/random-test.cc
        tests/math/wide_arith-test.cc

        tests/memory/allocation-test.cc
        tests/memory/large_allocations-test.cc
        tests/memory/default_memory_usage-test.cc
        tests/memory/node_allocation-test.cc
        tests/memory/node_allocation-default-test.cc
        tests/memory/node_allocation-patterns-test.cc
        tests/memory/node_allocation-sizes-test.cc
        tests/memory/node_allocation-slabs-test.cc
        tests/memory/node_allocation-handles-test.cc
        tests/memory/range_allocator-test.cc
        tests/memory/unique_ptr-test.cc
        tests/memory/shared_ptr-test.cc

        tests/container/array-test.cc
        tests/container/tuple-test.cc
        tests/container/variant-test.cc
        tests/container/fixed-array-test.cc
        tests/container/small_vector-test.cc
        tests/container/fixed_vector-test.cc
        tests/container/span-test.cc
        tests/container/strided_span-test.cc
        tests/container/pinned_data-test.cc
        tests/container/vector-test.cc
        tests/container/unique_vector-test.cc
        tests/container/unique_array-test.cc
        tests/container/ringbuffer-test.cc
        tests/container/fixed_ringbuffer-test.cc
        tests/container/bitset-test.cc
        tests/container/fixed_bitset-test.cc
        tests/container/disjoint_set-test.cc
        tests/container/map-test.cc
        tests/container/set-test.cc
        tests/container/byte_stream_builder-test.cc
        tests/container/key_value_cache-test.cc

        tests/sequence/sequence-test.cc
        tests/sequence/sequence-codegen-test.cc
        tests/sequence/sequence-adaptors-test.cc
        tests/sequence/sequence-containers-test.cc
        tests/sequence/sequence-reverse-test.cc
        tests/sequence/sequence-factories-test.cc
        tests/sequence/sequence-reductions-test.cc
        tests/sequence/sequence-groups-test.cc
        tests/sequence/sequence-compare-test.cc
        tests/sequence/sequence-lifetime-test.cc

        tests/string/conversion-test.cc
        tests/string/format-test.cc
        tests/string/from_string-test.cc
        tests/string/glob-test.cc
        tests/string/interned_string-test.cc
        tests/string/print-test.cc
        tests/string/string-test.cc
        tests/string/string_view-test.cc
        tests/string/to_chars-test.cc
        tests/string/to_debug_string-test.cc
        tests/string/uri-test.cc

        tests/function/function_ref-test.cc
        tests/function/unique_function-test.cc

        tests/error/crash-handler-test.cc
        tests/error/optional-test.cc
        tests/error/result-test.cc

        tests/streams/stream-test.cc
        tests/streams/span_stream-test.cc
        tests/streams/growing_stream-test.cc
        tests/streams/file_stream-test.cc
        tests/streams/read_line-test.cc

        tests/record/record-test.cc
        tests/record/record-domain-test.cc
        tests/record/record-console-test.cc
        tests/record/record-adoption-test.cc
        tests/record/record-frontends-test.cc
        tests/record/record-quantity-format-test.cc
        tests/record/record-stamp-test.cc
        tests/record/record-query-test.cc
        tests/record/record-compaction-test.cc
        tests/record/record-serialize-test.cc
        tests/record/record-reader-fixture-test.cc
        tests/record/record-trace-test.cc
        tests/record/record-async-scope-test.cc
        tests/record/record-sampling-test.cc
        tests/record/record-thread-scopes-test.cc
    tests/record/record-hot-functions-test.cc
    tests/record/record-retention-test.cc
    tests/record/record-splicing-test.cc

        tests/thread/async-test.cc
        tests/thread/async-ambient-test.cc
        tests/thread/async-backlog-test.cc
        tests/thread/async-coroutine-test.cc
        tests/thread/async-home-test.cc
        tests/thread/async-sticky-test.cc
        tests/thread/async-mutex-test.cc
        tests/thread/async-pool-test.cc
        tests/thread/async-parallel-for-test.cc
        tests/thread/atomic-test.cc
        tests/thread/chase_lev_deque-test.cc
        tests/thread/mutex-test.cc
        tests/thread/native_thread-test.cc
        tests/thread/thread-test.cc
        tests/thread/thread_pump-test.cc
        tests/thread/threaded_actor-test.cc
    )
    sc_nexus_binary(clean-core-test KINDS tests)

    target_link_libraries(clean-core-test
        PRIVATE
        clean-core
        nexus
        xxhash # tests/benchmarks/hash-benchmark.cc calls the raw XXH3 entry points directly
        blake3 # and the raw BLAKE3 ones, in the same table
    )

    # Browser test runner (Emscripten only): clean-core-test-web.html drives these tests one per frame.
    sc_add_nexus_web_runner(clean-core-test)
endif()

# Examples: how the API reads in practice, one binary per file. See docs/guides/examples.md.
add_subdirectory(examples)

# Coverage
option(CC_COVERAGE_MSVC "Enable MSVC native coverage" OFF)

# TARGET clean-core-test: coverage instruments the test binary, which SC_BUILD_TESTS=OFF does not build.
if(CC_COVERAGE_MSVC AND MSVC AND TARGET clean-core-test)
    # Debug info is required for sensible mapping
    target_compile_options(clean-core PRIVATE /Zi /Od)
    target_compile_options(clean-core-test PRIVATE /Zi /Od)

    # THIS is the critical bit to enable coverage
    target_link_options(clean-core-test PRIVATE /PROFILE)

    # Optional but helps avoid weirdness
    target_link_options(clean-core-test PRIVATE /DEBUG:FULL /INCREMENTAL:NO)
endif()

# Configuration diagnostics
option(CC_PRINT_CONFIG "Print clean-core configuration diagnostics" ON)

if(CC_PRINT_CONFIG)
    # Linker display name
    if(_CC_LINKER STREQUAL "")
        set(_cc_linker_name "system default")
    else()
        set(_cc_linker_name "${_CC_LINKER}")
    endif()

    # Threading mode: worth printing because SC_THREADS=OFF changes both behavior and struct layout, and a
    # stale build directory is otherwise indistinguishable from a fresh one.
    if(SC_THREADS)
        set(_cc_threads_name "OS threads (SC_THREADS=ON)")
    else()
        set(_cc_threads_name "single-threaded (SC_THREADS=OFF -> CC_HAS_THREADS 0)")
    endif()

    message(STATUS "")
    message(STATUS "[clean-core] Configuration:")
    if(CMAKE_C_COMPILER_ID)
        message(STATUS "  C compiler   : ${CMAKE_C_COMPILER} (${CMAKE_C_COMPILER_ID} ${CMAKE_C_COMPILER_VERSION})")
    endif()
    message(STATUS "  C++ compiler : ${CMAKE_CXX_COMPILER} (${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION})")
    message(STATUS "  OS           : ${CMAKE_SYSTEM_NAME}")
    message(STATUS "  Linker       : ${_cc_linker_name}")
    message(STATUS "  Threading    : ${_cc_threads_name}")
    message(STATUS "")
endif()

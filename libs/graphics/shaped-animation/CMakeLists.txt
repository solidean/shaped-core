cmake_minimum_required(VERSION 3.28)
project(shaped-animation LANGUAGES CXX)

# shaped-animation (sanim::): skeletons, the clips that move them, poses sampled and blended from clips, and skinning on the CPU.
# load_gltf reads a skinned model through babel's glTF reader; everything else is plain data over typed-geometry.
add_library(shaped-animation
    src/shaped-animation/animation.cc
    src/shaped-animation/skinning.cc
    src/shaped-animation/gltf_import.cc
)
target_sources(shaped-animation
    PUBLIC
    FILE_SET public_headers
    TYPE HEADERS
    BASE_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
    FILES
    src/shaped-animation/fwd.hh
    src/shaped-animation/animation.hh
    src/shaped-animation/skinning.hh
    src/shaped-animation/gltf_import.hh
)
target_compile_features(shaped-animation PUBLIC cxx_std_23)
target_include_directories(shaped-animation PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
target_link_libraries(shaped-animation PUBLIC clean-core typed-geometry babel-serializer)

if(SC_BUILD_TESTS)
    add_executable(shaped-animation-test
        tests/main.cc
        tests/animation-test.cc
        tests/gltf-import-test.cc
    )
    target_link_libraries(shaped-animation-test PRIVATE shaped-animation nexus)
    sc_nexus_binary(shaped-animation-test KINDS tests)
endif()

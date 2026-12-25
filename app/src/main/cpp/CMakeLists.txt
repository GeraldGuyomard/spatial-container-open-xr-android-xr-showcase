# Copyright 2026 Gerald Guyomard
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

cmake_minimum_required(VERSION 3.22)
project(spatialcontainer LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# --- Dawn (WebGPU) -----------------------------------------------------------
# Minimal download: a depth-1, blob-less clone of a pinned Chromium release branch, with a sparse
# checkout that leaves out what the CMake build never reads (Tint's test corpus alone is ~430 MB),
# then only the third-party deps this configuration needs (Vulkan backend, no tests/tools/GL/D3D/
# protobuf), each fetched at depth 1 at the exact commit Dawn pins as a submodule. The checkout
# lives in the module directory so all build variants share it. An existing checkout is reused as
# is: delete app/third_party/dawn to re-fetch it.
set(DAWN_GIT_BRANCH "chromium/7999")
set(DAWN_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/dawn")
set(DAWN_SPARSE_EXCLUDES /test/ /third_party/gn/ /webgpu-cts/ /docs/)
set(DAWN_REQUIRED_DEPS
    abseil-cpp
    jinja2
    markupsafe
    spirv-headers/src
    spirv-tools/src
    vulkan-headers/src
    vulkan-utility-libraries/src
    webgpu-headers/src
)

find_package(Git REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)

function(dawn_git)
    execute_process(COMMAND ${GIT_EXECUTABLE} ${ARGN}
        WORKING_DIRECTORY ${DAWN_SOURCE_DIR}
        RESULT_VARIABLE result OUTPUT_VARIABLE output OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "git ${ARGN} failed")
    endif()
    set(GIT_OUTPUT "${output}" PARENT_SCOPE)
endfunction()

if(NOT EXISTS "${DAWN_SOURCE_DIR}/CMakeLists.txt")
    message(STATUS "Cloning Dawn ${DAWN_GIT_BRANCH} (depth 1, sparse)")
    file(REMOVE_RECURSE "${DAWN_SOURCE_DIR}")  # A previous clone that stopped half-way.
    # --filter=blob:none downloads file contents only for the paths that get checked out.
    execute_process(
        COMMAND ${GIT_EXECUTABLE} clone --depth 1 --single-branch --branch ${DAWN_GIT_BRANCH}
                --no-tags --filter=blob:none --no-checkout
                https://dawn.googlesource.com/dawn ${DAWN_SOURCE_DIR}
        RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Failed to clone Dawn")
    endif()
    set(sparse_patterns "/*")
    foreach(path ${DAWN_SPARSE_EXCLUDES})
        list(APPEND sparse_patterns "!${path}")
    endforeach()
    dawn_git(sparse-checkout set --no-cone ${sparse_patterns})
    dawn_git(checkout -q ${DAWN_GIT_BRANCH})
endif()

foreach(dep ${DAWN_REQUIRED_DEPS})
    set(dep_dir "${DAWN_SOURCE_DIR}/third_party/${dep}")
    if(EXISTS "${dep_dir}/.fetched")
        continue()
    endif()
    dawn_git(ls-tree HEAD "third_party/${dep}")
    string(REGEX MATCH "commit ([0-9a-f]+)" _ "${GIT_OUTPUT}")
    set(dep_commit "${CMAKE_MATCH_1}")
    dawn_git(config -f .gitmodules --get "submodule.third_party/${dep}.url")
    set(dep_url "${GIT_OUTPUT}")
    message(STATUS "Fetching Dawn dependency ${dep} @ ${dep_commit} (depth 1)")
    file(REMOVE_RECURSE "${dep_dir}")
    file(MAKE_DIRECTORY "${dep_dir}")
    foreach(step "init -q" "remote add origin ${dep_url}"
                 "fetch -q --depth 1 --no-tags origin ${dep_commit}"
                 "checkout -q FETCH_HEAD")
        separate_arguments(step_args UNIX_COMMAND "${step}")
        execute_process(COMMAND ${GIT_EXECUTABLE} ${step_args} WORKING_DIRECTORY "${dep_dir}"
            RESULT_VARIABLE result)
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Failed to fetch ${dep}: git ${step}")
        endif()
    endforeach()
    file(TOUCH "${dep_dir}/.fetched")
endforeach()

set(DAWN_FETCH_DEPENDENCIES OFF CACHE BOOL "" FORCE)
set(DAWN_BUILD_MONOLITHIC_LIBRARY STATIC CACHE STRING "" FORCE)
set(DAWN_ENABLE_VULKAN ON CACHE BOOL "" FORCE)
set(DAWN_ENABLE_OPENGLES OFF CACHE BOOL "" FORCE)
set(DAWN_ENABLE_DESKTOP_GL OFF CACHE BOOL "" FORCE)
set(DAWN_ENABLE_NULL OFF CACHE BOOL "" FORCE)
set(DAWN_USE_GLFW OFF CACHE BOOL "" FORCE)
# No tests, benchmarks, fuzzers, samples or tools.
set(DAWN_BUILD_SAMPLES OFF CACHE BOOL "" FORCE)
set(DAWN_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(DAWN_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(DAWN_BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(DAWN_BUILD_NODE_BINDINGS OFF CACHE BOOL "" FORCE)
set(DAWN_BUILD_PROTOBUF OFF CACHE BOOL "" FORCE)
set(DAWN_ENABLE_SPIRV_VALIDATION OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_FUZZERS OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_CMD_TOOLS OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_TINTD OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_IR_BINARY OFF CACHE BOOL "" FORCE)
# Tint only needs WGSL in and SPIR-V out for Dawn's Vulkan backend.
set(TINT_BUILD_SPV_READER OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_GLSL_WRITER OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_GLSL_VALIDATOR OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_HLSL_WRITER OFF CACHE BOOL "" FORCE)
set(TINT_BUILD_MSL_WRITER OFF CACHE BOOL "" FORCE)
add_subdirectory(${DAWN_SOURCE_DIR} "${CMAKE_CURRENT_BINARY_DIR}/dawn" EXCLUDE_FROM_ALL)

# --- OpenXR loader (org.khronos.openxr:openxr_loader_for_android prefab) ------
find_package(OpenXR REQUIRED CONFIG)

# --- Shaders ------------------------------------------------------------------
# WGSL has no #include, so shaders/scene.wgsl goes through the C preprocessor (the compiler the
# build already uses) with WGSL defined, letting it include shader_types.h, the structs it shares
# with the C++ code. -P drops line markers, -undef drops predefined macros so no WGSL name is
# replaced by one. The result is embedded in a generated header as kSceneWgsl.
set(SHADER_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_custom_command(
    OUTPUT "${SHADER_GEN_DIR}/scene_wgsl.h"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${SHADER_GEN_DIR}"
    COMMAND ${CMAKE_C_COMPILER} -E -P -x c -undef -nostdinc -DWGSL
            -I "${CMAKE_CURRENT_SOURCE_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene.wgsl" -o "${SHADER_GEN_DIR}/scene.wgsl"
    COMMAND ${CMAKE_COMMAND} -DINPUT=${SHADER_GEN_DIR}/scene.wgsl
            -DOUTPUT=${SHADER_GEN_DIR}/scene_wgsl.h -DNAME=kSceneWgsl
            -P "${CMAKE_CURRENT_SOURCE_DIR}/embed_wgsl.cmake"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/scene.wgsl"
            "${CMAKE_CURRENT_SOURCE_DIR}/shader_types.h"
            "${CMAKE_CURRENT_SOURCE_DIR}/embed_wgsl.cmake"
    VERBATIM)

# --- App ----------------------------------------------------------------------
add_library(spatialcontainer SHARED
    main.cpp
    xr_app.cpp
    scene.cpp
    renderer.cpp
    plane_tracker.cpp
    hand_input.cpp
    scene_mesh.cpp
    growable_buffer.cpp
    mesh_arena.cpp
    "${SHADER_GEN_DIR}/scene_wgsl.h"
)
target_include_directories(spatialcontainer PRIVATE "${SHADER_GEN_DIR}")
# GL ES is only the session's graphics binding (see renderer.h); WebGPU does the rendering.
target_compile_definitions(spatialcontainer PRIVATE
    XR_USE_PLATFORM_ANDROID
    XR_USE_GRAPHICS_API_OPENGL_ES
)
target_link_libraries(spatialcontainer PRIVATE
    OpenXR::openxr_loader
    dawn::webgpu_dawn
    EGL
    android
    log
)

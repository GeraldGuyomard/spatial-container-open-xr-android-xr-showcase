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

# Wraps a preprocessed WGSL file in a C++ header as a raw string constant.
# Usage: cmake -DINPUT=<file.wgsl> -DOUTPUT=<header.h> -DNAME=<constant> -P embed_wgsl.cmake
file(READ "${INPUT}" wgsl)
get_filename_component(input_name "${INPUT}" NAME)
file(WRITE "${OUTPUT}"
    "// Generated from ${input_name} by embed_wgsl.cmake: do not edit.\n"
    "#pragma once\n"
    "inline constexpr char ${NAME}[] = R\"wgsl(\n${wgsl})wgsl\";\n")

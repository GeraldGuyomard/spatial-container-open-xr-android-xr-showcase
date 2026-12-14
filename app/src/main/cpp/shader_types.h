/*
 * Copyright 2026 Gerald Guyomard
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// Structs shared by the C++ code and the WGSL shaders, declared once.
//
// The C++ code includes this file normally. shaders/scene.wgsl includes it too: the build runs
// that shader through the C preprocessor with WGSL defined, so the same SHADER_* lines expand to
// WGSL syntax there and to C++ structs here (see CMakeLists.txt).
//
// A field's type is a WGSL type name. In C++ it becomes the twin type of the same name in the wgsl
// namespace below, aligned like WGSL lays it out in a uniform buffer (vec4f and mat4x4f columns
// are 16-byte aligned). A WGSL type without a twin fails to compile in C++: add the twin first,
// with its WGSL alignment (vec3f is 16-byte aligned but only 12 bytes long, so avoid it or pad it).

#ifndef SHADER_TYPES_H
#define SHADER_TYPES_H

// clang-format off: the macros below expand to WGSL as well as C++.
#ifdef WGSL

#define SHADER_STRUCT(name) struct name {
#define SHADER_FIELD(type, name) name : type,
#define SHADER_STRUCT_END };

#else

#include <array>
#include <cstddef>

namespace wgsl {
class alignas(16) vec4f {
public:
    std::array<float, 4> v{};
};
class alignas(16) mat4x4f {
public:
    std::array<float, 16> m{};  // Column-major, like Mat4: four vec4f columns.
};
}  // namespace wgsl

#define SHADER_STRUCT(name) \
    class name {            \
    public:
#define SHADER_FIELD(type, name) wgsl::type name{};
#define SHADER_STRUCT_END };

#endif

// Per-draw uniforms, one slot per draw per eye at a 256-byte stride (dynamic uniform offsets).
SHADER_STRUCT(Uniforms)
    SHADER_FIELD(mat4x4f, mvp)
    SHADER_FIELD(mat4x4f, model)
    SHADER_FIELD(vec4f, tint)  // rgb multiplies the colour, w selects the palette.
SHADER_STRUCT_END
// clang-format on

#ifndef WGSL
// The offsets WGSL gives these fields; the build fails if the C++ layout drifts from them.
static_assert(offsetof(Uniforms, mvp) == 0, "WGSL Uniforms.mvp is at offset 0");
static_assert(offsetof(Uniforms, model) == 64, "WGSL Uniforms.model is at offset 64");
static_assert(offsetof(Uniforms, tint) == 128, "WGSL Uniforms.tint is at offset 128");
static_assert(sizeof(Uniforms) == 144, "WGSL Uniforms is 144 bytes");
static_assert(alignof(Uniforms) == 16, "WGSL Uniforms is 16-byte aligned");
#endif

#undef SHADER_STRUCT
#undef SHADER_FIELD
#undef SHADER_STRUCT_END

#endif  // SHADER_TYPES_H

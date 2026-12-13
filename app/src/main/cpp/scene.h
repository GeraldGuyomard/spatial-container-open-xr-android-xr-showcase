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

#pragma once

// The scene, independent of the GPU: geometry, the per-frame draw list (plane outlines, hand rays,
// hit markers and placed cubes), eye matrices and the per-draw uniform bytes the renderer uploads.

#include <openxr/openxr.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "xr_math.h"

// Clip planes of the projection matrices.
constexpr float kNearZ = 0.05f;
constexpr float kFarZ = 100.0f;

struct Vertex {
    float position[3];
    float normal[3];
    float color[3];
};

// Unit cube (positions in [-1, 1]) with per-face normals, as an indexed triangle list.
void BuildCube(std::vector<Vertex>* vertices, std::vector<uint16_t>* indices);

struct EyeView {
    // Projection uses [0, 1] clip depth and +Y up in clip space (WebGPU conventions).
    Mat4 viewProjection;
    uint32_t viewportX, viewportY, viewportWidth, viewportHeight;
};

// Both eyes side by side in one image of (2 * eyeWidth) x eyeHeight.
void BuildEyeViews(const XrView (&views)[2], uint32_t eyeWidth, uint32_t eyeHeight,
                   EyeView (&eyes)[2]);

// What the app knows this frame, all in world space (a fixed LOCAL reference space). BuildScene
// turns it into draws in the container's space.
struct ScenePlane {
    XrVector3f corners[4];  // In order around the rectangle.
};

struct SceneRay {
    bool visible = false;
    XrVector3f origin{};
    XrVector3f end{};  // The hit point, or a fixed length along the ray.
    bool hit = false;
    XrVector3f hitNormal{};
    bool pinching = false;
};

struct SceneCube {
    XrVector3f base;  // Where it rests on the plane: the bottom center of its box.
    float spawnSeconds;
};

struct SceneInput {
    float timeSeconds = 0.0f;
    Mat4 worldToContainer = Mat4::Identity();
    std::vector<ScenePlane> planes;
    SceneRay rays[2];
    std::vector<SceneCube> cubes;
};

// Most draws per eye: one for all the lines, the rest for cubes.
constexpr uint32_t kMaxDraws = 48;
// Capacity of each target's line vertex buffer.
constexpr uint32_t kMaxLineVertices = 4096;

struct Draw {
    enum class Mesh { Cube, Lines } mesh;
    Mat4 model;     // Object to container space.
    float tint[4];  // rgb multiplies the colour; w selects the cube palette (0 cool, 1 white).
};

struct SceneDraws {
    std::vector<Draw> draws;   // At most kMaxDraws.
    std::vector<Vertex> lines; // Line list in world space, drawn by the Lines draw.
};

void BuildScene(const SceneInput& input, SceneDraws* out);

// Per-draw uniforms, one slot per draw per eye at a 256-byte stride (dynamic uniform offsets).
//
// The WGSL struct below and the C++ struct after it describe the same bytes: change them
// together. WGSL lays out uniforms with its own alignment rules (vec3f and vec4f are 16-byte
// aligned, arrays have a 16-byte stride, a struct's size rounds up to its largest alignment), so
// the C++ fields use explicitly aligned types and the static_asserts check every offset against
// the WGSL layout. Avoid vec3f and lone f32 fields, or pad them with named fields on both sides.
inline constexpr char kUniformsWgsl[] = R"(
struct Uniforms {
    mvp : mat4x4f,    // Offset 0, size 64.
    model : mat4x4f,  // Offset 64, size 64.
    tint : vec4f,     // Offset 128, size 16: rgb multiplies the colour, w selects the palette.
};                    // Size 144.
)";

struct alignas(16) WgslVec4f {
    float v[4];
};
struct alignas(16) WgslMat4x4f {
    float m[16];  // Column-major, like Mat4: four vec4f columns.
};

struct Uniforms {
    WgslMat4x4f mvp;
    WgslMat4x4f model;
    WgslVec4f tint;
};
static_assert(offsetof(Uniforms, mvp) == 0, "WGSL Uniforms.mvp is at offset 0");
static_assert(offsetof(Uniforms, model) == 64, "WGSL Uniforms.model is at offset 64");
static_assert(offsetof(Uniforms, tint) == 128, "WGSL Uniforms.tint is at offset 128");
static_assert(sizeof(Uniforms) == 144, "WGSL Uniforms is 144 bytes");
static_assert(alignof(Uniforms) == 16, "WGSL Uniforms is 16-byte aligned");
constexpr uint32_t kUniformStride = 256;
constexpr uint32_t kUniformBufferSize = kUniformStride * kMaxDraws * 2;

inline uint32_t UniformOffset(uint32_t eye, uint32_t draw) {
    return (eye * kMaxDraws + draw) * kUniformStride;
}

// Fills `out` (kUniformBufferSize bytes) with the uniforms of every draw for both eyes.
void PackUniforms(const EyeView (&eyes)[2], const SceneDraws& draws, uint8_t* out);

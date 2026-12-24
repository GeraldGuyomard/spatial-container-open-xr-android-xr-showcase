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

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "shader_types.h"
#include "xr_math.h"

// Clip planes of the projection matrices.
constexpr float kNearZ = 0.05f;
constexpr float kFarZ = 100.0f;

class Vertex
{
public:
    std::array<float, 3> position{};
    std::array<float, 3> normal{};
    std::array<float, 3> color{};
};
// The renderer's vertex layout: three tightly packed float3 attributes.
static_assert(offsetof(Vertex, normal) == 3 * sizeof(float), "Vertex.normal follows position");
static_assert(offsetof(Vertex, color) == 6 * sizeof(float), "Vertex.color follows normal");
static_assert(sizeof(Vertex) == 9 * sizeof(float), "Vertex is three packed float3");

// Unit cube (positions in [-1, 1]) with per-face normals, as an indexed triangle list.
void buildCube(std::vector<Vertex>* vertices, std::vector<uint16_t>* indices);

class EyeView
{
public:
    // Projection uses [0, 1] clip depth and +Y up in clip space (WebGPU conventions).
    Mat4 viewProjection = Mat4::identity();
    uint32_t viewportX = 0;
    uint32_t viewportY = 0;
    uint32_t viewportWidth = 0;
    uint32_t viewportHeight = 0;
};
using EyeViews = std::array<EyeView, 2>;

// Both eyes side by side in one image of (2 * eyeWidth) x eyeHeight.
EyeViews buildEyeViews(const std::array<XrView, 2>& views, uint32_t eyeWidth, uint32_t eyeHeight);

// What the app knows this frame, all in world space (a fixed LOCAL reference space). buildScene
// turns it into draws in the container's space.
class ScenePlane
{
public:
    std::array<XrVector3f, 4> corners{};  // In order around the rectangle.
    bool vertical = false;                // Drawn in its own colour.
};

class SceneRay
{
public:
    bool visible = false;
    XrVector3f origin{};
    XrVector3f end{};  // The hit point, or a fixed length along the ray.
    bool hit = false;
    XrVector3f hitNormal{};
    bool pinching = false;
};

class SceneCube
{
public:
    XrVector3f base{};  // Where it rests on the plane: the bottom center of its box.
    float spawnSeconds = 0.0f;
};

// The button above the left palm that leaves immersive mode.
class SceneButton
{
public:
    bool visible = false;
    bool hovered = false;
    std::array<XrVector3f, 4> corners{};  // In order around the square.
};

// The scene mesh's wireframe in world space, viewing a SceneMeshData that XrApp keeps alive for
// the frame. `generation` changes whenever the data does.
class SceneMeshView
{
public:
    bool visible = false;
    uint64_t generation = 0;
    std::span<const Vertex> vertices;
    std::span<const uint32_t> lineIndices;  // Line list into vertices.
};

// The scene mesh's colour: lime, unlike the planes (cyan, magenta), markers and buttons.
constexpr std::array<float, 3> kSceneMeshColor{0.55f, 0.95f, 0.35f};

class SceneInput
{
public:
    float timeSeconds = 0.0f;
    Mat4 worldToContainer = Mat4::identity();
    std::vector<ScenePlane> planes;
    std::array<SceneRay, 2> rays{};
    std::vector<SceneCube> cubes;
    SceneButton exitButton{};
    SceneMeshView mesh{};
};

// Most draws per eye: one for all the lines, the rest for cubes.
constexpr uint32_t kMaxDraws = 48;
// Capacity of each target's line vertex buffer.
constexpr uint32_t kMaxLineVertices = 4096;

class Draw
{
public:
    enum class Mesh
    {
        Cube,
        Lines,
        SceneMesh,  // SceneDraws::mesh, as an indexed line list.
    };

    Mesh mesh = Mesh::Cube;
    Mat4 model = Mat4::identity();  // Object to container space.
    // rgb multiplies the colour; w selects the cube palette (0 cool, 1 white).
    std::array<float, 4> tint{1.0f, 1.0f, 1.0f, 0.0f};
};

class SceneDraws
{
public:
    std::vector<Draw> draws;    // At most kMaxDraws.
    std::vector<Vertex> lines;  // Line list in world space, drawn by the Lines draw.
    SceneMeshView mesh{};       // Drawn by the SceneMesh draw.
};

void buildScene(const SceneInput& input, SceneDraws* out);

// Uniforms (shader_types.h): one slot per draw per eye at this stride (dynamic uniform offsets).
constexpr uint32_t kUniformStride = 256;
constexpr uint32_t kUniformBufferSize = kUniformStride * kMaxDraws * 2;

inline uint32_t uniformOffset(uint32_t eye, uint32_t draw)
{
    return (eye * kMaxDraws + draw) * kUniformStride;
}

// Fills `out` (kUniformBufferSize bytes) with the uniforms of every draw for both eyes.
void packUniforms(const EyeViews& eyes, const SceneDraws& draws, std::span<uint8_t> out);

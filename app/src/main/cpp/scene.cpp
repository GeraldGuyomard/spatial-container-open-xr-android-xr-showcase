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

#include "scene.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstring>
#include <utility>

void buildCube(std::vector<Vertex>* vertices, std::vector<uint16_t>* indices)
{
    using Float3 = std::array<float, 3>;
    class Face
    {
    public:
        Float3 normal{};
        Float3 u{};
        Float3 v{};
        Float3 color{};
    };
    const std::array<Face, 6> faces{{
            {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0.92f, 0.30f, 0.25f}},
            {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}, {0.25f, 0.75f, 0.35f}},
            {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}, {0.24f, 0.86f, 0.52f}},
            {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}, {0.95f, 0.75f, 0.20f}},
            {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0.26f, 0.52f, 0.96f}},
            {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}, {0.70f, 0.40f, 0.90f}},
    }};
    for (const Face& f : faces)
    {
        const auto base = static_cast<uint16_t>(vertices->size());
        constexpr std::array<std::pair<int, int>, 4> kCorners{{{-1, -1}, {1, -1}, {1, 1}, {-1, 1}}};
        for (const auto& [su, sv] : kCorners)
        {
            Vertex vertex{};
            for (int i = 0; i < 3; ++i)
            {
                vertex.position[i] = f.normal[i] + su * f.u[i] + sv * f.v[i];
                vertex.normal[i] = f.normal[i];
                vertex.color[i] = f.color[i];
            }
            vertices->push_back(vertex);
        }
        for (uint16_t i : {0, 1, 2, 0, 2, 3}) indices->push_back(base + i);
    }
}

EyeViews buildEyeViews(const std::array<XrView, 2>& views, uint32_t eyeWidth, uint32_t eyeHeight)
{
    EyeViews eyes{};
    for (uint32_t eye = 0; eye < eyes.size(); ++eye)
    {
        const Mat4 view = Mat4::fromPose(views[eye].pose).rigidInverse();
        eyes[eye].viewProjection = Mat4::projection(views[eye].fov, kNearZ, kFarZ) * view;
        eyes[eye].viewportX = eye * eyeWidth;
        eyes[eye].viewportY = 0;
        eyes[eye].viewportWidth = eyeWidth;
        eyes[eye].viewportHeight = eyeHeight;
    }
    return eyes;
}

namespace
{

// Placed "containers": a box of this half size resting on the plane, with the cube inside.
constexpr float kBoxHalf = 0.15f;
constexpr float kCubeHalf = 0.4f * 2.0f * kBoxHalf;  // Same proportion as the original content.
constexpr float kSpawnSeconds = 0.3f;                // Grow-in animation.
constexpr float kRingRadius = 0.03f;
constexpr int kRingSegments = 16;

using Color = std::array<float, 3>;
constexpr Color kPlaneColor{0.30f, 0.80f, 0.95f};
constexpr Color kVerticalPlaneColor{0.90f, 0.35f, 0.85f};
constexpr Color kBoxColor{0.30f, 0.90f, 1.00f};
constexpr Color kRayHitColor{1.00f, 1.00f, 1.00f};
constexpr Color kRayMissColor{0.45f, 0.45f, 0.50f};
constexpr Color kMarkerColor{1.00f, 0.85f, 0.25f};
constexpr Color kExitColor{0.95f, 0.25f, 0.25f};
constexpr Color kExitHoverColor{1.00f, 0.60f, 0.55f};

void addLine(std::vector<Vertex>* lines, const XrVector3f& a, const XrVector3f& b,
             const Color& color)
{
    if (lines->size() + 2 > kMaxLineVertices) return;
    for (const XrVector3f& p : {a, b}) lines->push_back({{p.x, p.y, p.z}, {0, 0, 0}, color});
}

// The 12 edges of an axis-aligned box.
void addBoxEdges(std::vector<Vertex>* lines, const XrVector3f& center, float half,
                 const Color& color)
{
    auto corner = [&](int i)
    {
        return center + XrVector3f{(i & 1) != 0 ? half : -half, (i & 2) != 0 ? half : -half,
                                   (i & 4) != 0 ? half : -half};
    };
    for (int a = 0; a < 8; ++a)
    {
        for (int bit : {1, 2, 4})
        {
            if ((a & bit) == 0) addLine(lines, corner(a), corner(a | bit), color);
        }
    }
}

// A flat ring on the surface at `center`, plus a short tick along the normal. While pinching,
// spokes fill it in.
void addHitMarker(std::vector<Vertex>* lines, const XrVector3f& center, const XrVector3f& normal,
                  bool pinching)
{
    const XrVector3f reference =
            std::fabs(normal.x) < 0.9f ? XrVector3f{1, 0, 0} : XrVector3f{0, 0, 1};
    const XrVector3f u = normalize(cross(normal, reference));
    const XrVector3f v = cross(normal, u);
    const XrVector3f lifted = center + normal * 0.003f;  // Avoid z-fighting with the plane.
    auto onRing = [&](int i)
    {
        const float angle = 2.0f * 3.14159265f * static_cast<float>(i) / kRingSegments;
        return lifted + u * (kRingRadius * std::cos(angle)) + v * (kRingRadius * std::sin(angle));
    };
    for (int i = 0; i < kRingSegments; ++i)
    {
        addLine(lines, onRing(i), onRing(i + 1), kMarkerColor);
        if (pinching && i % 2 == 0) addLine(lines, lifted, onRing(i), kMarkerColor);
    }
    addLine(lines, lifted, lifted + normal * 0.05f, kMarkerColor);
}

}  // namespace

void buildScene(const SceneInput& in, SceneDraws* out)
{
    out->draws.clear();
    out->lines.clear();
    std::vector<Vertex>& lines = out->lines;

    for (const ScenePlane& plane : in.planes)
    {
        for (size_t i = 0; i < plane.corners.size(); ++i)
        {
            addLine(&lines, plane.corners[i], plane.corners[(i + 1) % plane.corners.size()],
                    plane.vertical ? kVerticalPlaneColor : kPlaneColor);
        }
    }
    for (const SceneRay& ray : in.rays)
    {
        if (!ray.visible) continue;
        addLine(&lines, ray.origin, ray.end, ray.hit ? kRayHitColor : kRayMissColor);
        if (ray.hit) addHitMarker(&lines, ray.end, ray.hitNormal, ray.pinching);
    }

    if (in.exitButton.visible)
    {
        // A square with a cross: "leave immersive mode".
        const std::array<XrVector3f, 4>& c = in.exitButton.corners;
        const Color& color = in.exitButton.hovered ? kExitHoverColor : kExitColor;
        for (size_t i = 0; i < c.size(); ++i) addLine(&lines, c[i], c[(i + 1) % c.size()], color);
        addLine(&lines, c[0], c[2], color);
        addLine(&lines, c[1], c[3], color);
    }

    // One draw for every line, already in world space.
    out->draws.push_back({Draw::Mesh::Lines, in.worldToContainer, {1.0f, 1.0f, 1.0f, 0.0f}});
    // The scene mesh, also in world space: its vertices are white, the tint gives the colour.
    out->mesh = in.mesh;
    if (in.mesh.visible && !in.mesh.lineIndices.empty())
    {
        out->draws.push_back({Draw::Mesh::SceneMesh,
                              in.worldToContainer,
                              {kSceneMeshColor[0], kSceneMeshColor[1], kSceneMeshColor[2], 0.0f}});
    }

    for (const SceneCube& cube : in.cubes)
    {
        if (out->draws.size() >= kMaxDraws) break;
        const float age = in.timeSeconds - cube.spawnSeconds;
        const float grow = std::clamp(age / kSpawnSeconds, 0.0f, 1.0f);
        const XrVector3f center = cube.base + XrVector3f{0.0f, kBoxHalf, 0.0f};
        addBoxEdges(&lines, center, kBoxHalf * grow, kBoxColor);
        const Mat4 model = in.worldToContainer * Mat4::translation(center) *
                           Mat4::rotationY(age * 0.8f) * Mat4::rotationX(age * 0.5f) *
                           Mat4::scale(kCubeHalf * grow);
        out->draws.push_back({Draw::Mesh::Cube, model, {1.0f, 1.0f, 1.0f, 0.0f}});
    }
}

void packUniforms(const EyeViews& eyes, const SceneDraws& scene, std::span<uint8_t> out)
{
    assert(out.size() >= kUniformBufferSize);
    std::fill(out.begin(), out.end(), uint8_t{0});
    for (uint32_t eye = 0; eye < eyes.size(); ++eye)
    {
        for (uint32_t i = 0; i < scene.draws.size() && i < kMaxDraws; ++i)
        {
            const Draw& draw = scene.draws[i];
            Uniforms u{};
            u.mvp.m = (eyes[eye].viewProjection * draw.model).m;
            u.model.m = draw.model.m;
            u.tint.v = draw.tint;
            // Uniforms is trivially copyable, laid out like the WGSL struct (shader_types.h).
            std::memcpy(out.data() + uniformOffset(eye, i), &u, sizeof(u));
        }
    }
}

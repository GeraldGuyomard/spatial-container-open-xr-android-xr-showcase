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
#include <cmath>
#include <cstring>
#include <utility>

void BuildCube(std::vector<Vertex>* vertices, std::vector<uint16_t>* indices) {
    struct Face {
        float normal[3], u[3], v[3], color[3];
    };
    const Face faces[] = {
            {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}, {0.92f, 0.30f, 0.25f}},
            {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}, {0.25f, 0.75f, 0.35f}},
            {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}, {0.24f, 0.86f, 0.52f}},
            {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}, {0.95f, 0.75f, 0.20f}},
            {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}, {0.26f, 0.52f, 0.96f}},
            {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}, {0.70f, 0.40f, 0.90f}},
    };
    for (const Face& f : faces) {
        const auto base = static_cast<uint16_t>(vertices->size());
        constexpr std::pair<int, int> kCorners[] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
        for (const auto& [su, sv] : kCorners) {
            Vertex vertex{};
            for (int i = 0; i < 3; ++i) {
                vertex.position[i] = f.normal[i] + su * f.u[i] + sv * f.v[i];
                vertex.normal[i] = f.normal[i];
                vertex.color[i] = f.color[i];
            }
            vertices->push_back(vertex);
        }
        for (uint16_t i : {0, 1, 2, 0, 2, 3}) indices->push_back(base + i);
    }
}

void BuildEyeViews(const XrView (&views)[2], uint32_t eyeWidth, uint32_t eyeHeight,
                   EyeView (&eyes)[2]) {
    for (uint32_t eye = 0; eye < 2; ++eye) {
        const Mat4 view = Mat4::FromPose(views[eye].pose).RigidInverse();
        eyes[eye].viewProjection = Mat4::Projection(views[eye].fov, kNearZ, kFarZ) * view;
        eyes[eye].viewportX = eye * eyeWidth;
        eyes[eye].viewportY = 0;
        eyes[eye].viewportWidth = eyeWidth;
        eyes[eye].viewportHeight = eyeHeight;
    }
}

namespace {

// Placed "containers": a box of this half size resting on the plane, with the cube inside.
constexpr float kBoxHalf = 0.15f;
constexpr float kCubeHalf = 0.4f * 2.0f * kBoxHalf;  // Same proportion as the original content.
constexpr float kSpawnSeconds = 0.3f;                // Grow-in animation.
constexpr float kRingRadius = 0.03f;
constexpr int kRingSegments = 16;

constexpr float kPlaneColor[3] = {0.30f, 0.80f, 0.95f};
constexpr float kBoxColor[3] = {0.30f, 0.90f, 1.00f};
constexpr float kRayHitColor[3] = {1.00f, 1.00f, 1.00f};
constexpr float kRayMissColor[3] = {0.45f, 0.45f, 0.50f};
constexpr float kMarkerColor[3] = {1.00f, 0.85f, 0.25f};

void AddLine(std::vector<Vertex>* lines, const XrVector3f& a, const XrVector3f& b,
             const float (&color)[3]) {
    if (lines->size() + 2 > kMaxLineVertices) return;
    for (const XrVector3f& p : {a, b}) {
        lines->push_back({{p.x, p.y, p.z}, {0, 0, 0}, {color[0], color[1], color[2]}});
    }
}

// The 12 edges of an axis-aligned box.
void AddBoxEdges(std::vector<Vertex>* lines, const XrVector3f& center, float half,
                 const float (&color)[3]) {
    auto corner = [&](int i) {
        return center + XrVector3f{i & 1 ? half : -half, i & 2 ? half : -half, i & 4 ? half : -half};
    };
    for (int a = 0; a < 8; ++a) {
        for (int bit : {1, 2, 4}) {
            if ((a & bit) == 0) AddLine(lines, corner(a), corner(a | bit), color);
        }
    }
}

// A flat ring on the surface at `center`, plus a short tick along the normal. While pinching,
// spokes fill it in.
void AddHitMarker(std::vector<Vertex>* lines, const XrVector3f& center, const XrVector3f& normal,
                  bool pinching) {
    const XrVector3f reference =
            std::fabs(normal.x) < 0.9f ? XrVector3f{1, 0, 0} : XrVector3f{0, 0, 1};
    const XrVector3f u = Normalize(Cross(normal, reference));
    const XrVector3f v = Cross(normal, u);
    const XrVector3f lifted = center + normal * 0.003f;  // Avoid z-fighting with the plane.
    auto onRing = [&](int i) {
        const float angle = 2.0f * 3.14159265f * static_cast<float>(i) / kRingSegments;
        return lifted + u * (kRingRadius * std::cos(angle)) + v * (kRingRadius * std::sin(angle));
    };
    for (int i = 0; i < kRingSegments; ++i) {
        AddLine(lines, onRing(i), onRing(i + 1), kMarkerColor);
        if (pinching && i % 2 == 0) AddLine(lines, lifted, onRing(i), kMarkerColor);
    }
    AddLine(lines, lifted, lifted + normal * 0.05f, kMarkerColor);
}

}  // namespace

void BuildScene(const SceneInput& in, SceneDraws* out) {
    out->draws.clear();
    out->lines.clear();
    std::vector<Vertex>& lines = out->lines;

    for (const ScenePlane& plane : in.planes) {
        for (int i = 0; i < 4; ++i) {
            AddLine(&lines, plane.corners[i], plane.corners[(i + 1) % 4], kPlaneColor);
        }
    }
    for (const SceneRay& ray : in.rays) {
        if (!ray.visible) continue;
        AddLine(&lines, ray.origin, ray.end, ray.hit ? kRayHitColor : kRayMissColor);
        if (ray.hit) AddHitMarker(&lines, ray.end, ray.hitNormal, ray.pinching);
    }

    // One draw for every line, already in world space.
    out->draws.push_back({Draw::Mesh::Lines, in.worldToContainer, {1.0f, 1.0f, 1.0f, 0.0f}});

    for (const SceneCube& cube : in.cubes) {
        if (out->draws.size() >= kMaxDraws) break;
        const float age = in.timeSeconds - cube.spawnSeconds;
        const float grow = std::clamp(age / kSpawnSeconds, 0.0f, 1.0f);
        const XrVector3f center = cube.base + XrVector3f{0.0f, kBoxHalf, 0.0f};
        AddBoxEdges(&lines, center, kBoxHalf * grow, kBoxColor);
        const Mat4 model = in.worldToContainer * Mat4::Translation(center) *
                           Mat4::RotationY(age * 0.8f) * Mat4::RotationX(age * 0.5f) *
                           Mat4::Scale(kCubeHalf * grow);
        out->draws.push_back({Draw::Mesh::Cube, model, {1.0f, 1.0f, 1.0f, 0.0f}});
    }
}

void PackUniforms(const EyeView (&eyes)[2], const SceneDraws& scene, uint8_t* out) {
    std::memset(out, 0, kUniformBufferSize);
    for (uint32_t eye = 0; eye < 2; ++eye) {
        for (uint32_t i = 0; i < scene.draws.size() && i < kMaxDraws; ++i) {
            const Draw& draw = scene.draws[i];
            Uniforms u{};
            std::memcpy(u.mvp.m, (eyes[eye].viewProjection * draw.model).m, sizeof(u.mvp.m));
            std::memcpy(u.model.m, draw.model.m, sizeof(u.model.m));
            std::memcpy(u.tint.v, draw.tint, sizeof(u.tint.v));
            std::memcpy(out + UniformOffset(eye, i), &u, sizeof(u));
        }
    }
}

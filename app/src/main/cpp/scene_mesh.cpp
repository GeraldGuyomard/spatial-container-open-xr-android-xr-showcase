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

#include "scene_mesh.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_set>

#include "log.h"
#include "xr_math.h"

namespace
{

// How often the mesh is snapshotted, and the box around the head it covers (edge to edge).
constexpr XrDuration kSnapshotInterval = 500'000'000;  // 0.5 s.
constexpr XrExtent3Df kSnapshotExtents = {8.0f, 4.0f, 8.0f};
// A mesh vertex counts for a plane's precision figure when it lies inside the plane's rectangle
// and closer than this to it.
constexpr float kPlaneFitReach = 0.10f;

template <typename T>
bool load(XrInstance instance, const char* name, T* function)
{
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name,
                                        reinterpret_cast<PFN_xrVoidFunction*>(function))))
    {
        LOGE("Missing OpenXR function %s", name);
        return false;
    }
    return true;
}

const char* stateName(XrSceneMeshTrackingStateANDROID state)
{
    switch (state)
    {
        case XR_SCENE_MESH_TRACKING_STATE_INITIALIZING_ANDROID:
            return "initializing";
        case XR_SCENE_MESH_TRACKING_STATE_TRACKING_ANDROID:
            return "tracking";
        case XR_SCENE_MESH_TRACKING_STATE_WAITING_ANDROID:
            return "waiting";
        case XR_SCENE_MESH_TRACKING_STATE_ERROR_ANDROID:
            return "error";
        default:
            return "unknown";
    }
}

// The value at `fraction` (0..1) of `values`, which it partially reorders.
float percentile(std::vector<float>& values, float fraction)
{
    if (values.empty()) return 0.0f;
    const auto index = static_cast<size_t>(fraction * static_cast<float>(values.size() - 1));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(index),
                     values.end());
    return values[index];
}

}  // namespace

bool SceneMeshTracker::initialize(XrInstance instance, XrSystemId systemId, XrSession session)
{
    if (!load(instance, "xrEnumerateSupportedSemanticLabelSetsANDROID",
              &_xrEnumerateSupportedSemanticLabelSetsANDROID) ||
        !load(instance, "xrCreateSceneMeshingTrackerANDROID",
              &_xrCreateSceneMeshingTrackerANDROID) ||
        !load(instance, "xrDestroySceneMeshingTrackerANDROID",
              &_xrDestroySceneMeshingTrackerANDROID) ||
        !load(instance, "xrCreateSceneMeshSnapshotANDROID", &_xrCreateSceneMeshSnapshotANDROID) ||
        !load(instance, "xrDestroySceneMeshSnapshotANDROID", &_xrDestroySceneMeshSnapshotANDROID) ||
        !load(instance, "xrGetAllSubmeshStatesANDROID", &_xrGetAllSubmeshStatesANDROID) ||
        !load(instance, "xrGetSubmeshDataANDROID", &_xrGetSubmeshDataANDROID))
    {
        return false;
    }

    XrSystemSceneMeshingPropertiesANDROID meshingProperties{
            XR_TYPE_SYSTEM_SCENE_MESHING_PROPERTIES_ANDROID};
    XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
    systemProperties.next = &meshingProperties;
    if (XR_FAILED(xrGetSystemProperties(instance, systemId, &systemProperties)) ||
        meshingProperties.supportsSceneMeshing == XR_FALSE)
    {
        LOGE("The system doesn't support scene meshing: the mesh is off");
        return false;
    }

    uint32_t count = 0;
    std::vector<XrSceneMeshSemanticLabelSetANDROID> labelSets;
    if (XR_SUCCEEDED(_xrEnumerateSupportedSemanticLabelSetsANDROID(instance, systemId, 0, &count,
                                                                   nullptr)))
    {
        labelSets.resize(count);
        _xrEnumerateSupportedSemanticLabelSetsANDROID(instance, systemId, count, &count,
                                                      labelSets.data());
    }
    const bool hasDefaultLabels =
            std::find(labelSets.begin(), labelSets.end(),
                      XR_SCENE_MESH_SEMANTIC_LABEL_SET_DEFAULT_ANDROID) != labelSets.end();

    XrSceneMeshingTrackerCreateInfoANDROID createInfo{
            XR_TYPE_SCENE_MESHING_TRACKER_CREATE_INFO_ANDROID};
    createInfo.semanticLabelSet = hasDefaultLabels
                                          ? XR_SCENE_MESH_SEMANTIC_LABEL_SET_DEFAULT_ANDROID
                                          : XR_SCENE_MESH_SEMANTIC_LABEL_SET_NONE_ANDROID;
    createInfo.enableNormals = XR_FALSE;  // The wireframe doesn't need them.
    XrSceneMeshingTrackerANDROID tracker = XR_NULL_HANDLE;
    const XrResult result = _xrCreateSceneMeshingTrackerANDROID(session, &createInfo, &tracker);
    if (XR_FAILED(result))
    {
        // Typically XR_ERROR_PERMISSION_INSUFFICIENT without SCENE_UNDERSTANDING_FINE.
        LOGE("xrCreateSceneMeshingTrackerANDROID failed: %d: the mesh is off", result);
        return false;
    }
    _tracker = XrSceneMeshingTrackerPtr(
            tracker, XrSceneMeshingTrackerDeleter{_xrDestroySceneMeshingTrackerANDROID});
    LOGI("Scene meshing tracker created (semantic labels: %s)",
         hasDefaultLabels ? "default" : "none");
    return true;
}

void SceneMeshTracker::update(XrSpace worldSpace, const XrVector3f& head, XrTime time,
                              const std::vector<Plane>& planes)
{
    if (_tracker == nullptr || _failed) return;
    if (time - _lastSnapshotTime < kSnapshotInterval) return;
    _lastSnapshotTime = time;
    const auto start = std::chrono::steady_clock::now();

    XrSceneMeshSnapshotCreateInfoANDROID createInfo{
            XR_TYPE_SCENE_MESH_SNAPSHOT_CREATE_INFO_ANDROID};
    createInfo.baseSpace = worldSpace;
    createInfo.time = time;
    createInfo.boundingBox.center.orientation.w = 1.0f;
    createInfo.boundingBox.center.position = head;
    createInfo.boundingBox.extents = kSnapshotExtents;
    XrSceneMeshSnapshotCreationResultANDROID creation{
            XR_TYPE_SCENE_MESH_SNAPSHOT_CREATION_RESULT_ANDROID};
    const XrResult result =
            _xrCreateSceneMeshSnapshotANDROID(_tracker.get(), &createInfo, &creation);
    if (XR_FAILED(result))
    {
        LOGE("xrCreateSceneMeshSnapshotANDROID failed: %d", result);
        return;
    }
    const XrSceneMeshSnapshotPtr snapshot(
            creation.snapshot, XrSceneMeshSnapshotDeleter{_xrDestroySceneMeshSnapshotANDROID});

    if (creation.trackingState != _stats.state)
    {
        LOGI("Scene mesh tracking state: %s", stateName(creation.trackingState));
        _stats.state = creation.trackingState;
    }
    if (creation.trackingState == XR_SCENE_MESH_TRACKING_STATE_ERROR_ANDROID)
    {
        LOGE("Scene meshing is in an error state: the mesh stops updating");
        _failed = true;
        return;
    }
    // Snapshots taken while not tracking may be stale or empty: try again later.
    if (creation.trackingState != XR_SCENE_MESH_TRACKING_STATE_TRACKING_ANDROID) return;

    uint32_t count = 0;
    if (XR_FAILED(_xrGetAllSubmeshStatesANDROID(snapshot.get(), 0, &count, nullptr))) return;
    std::vector<XrSceneSubmeshStateANDROID> states(count, {XR_TYPE_SCENE_SUBMESH_STATE_ANDROID});
    if (count > 0 &&
        XR_FAILED(_xrGetAllSubmeshStatesANDROID(snapshot.get(), count, &count, states.data())))
    {
        return;
    }

    // Compare with the cache: what to fetch, what to drop.
    std::vector<XrSceneSubmeshStateANDROID> changed;
    uint32_t added = 0;
    for (const XrSceneSubmeshStateANDROID& state : states)
    {
        Uuid id{};
        std::copy(std::begin(state.submeshId.data), std::end(state.submeshId.data), id.begin());
        const auto found = _submeshes.find(id);
        if (found == _submeshes.end())
        {
            changed.push_back(state);
            ++added;
        }
        else if (state.lastUpdatedTime > found->second.lastUpdatedTime)
        {
            changed.push_back(state);
        }
    }
    std::vector<Uuid> current;
    current.reserve(states.size());
    for (const XrSceneSubmeshStateANDROID& state : states)
    {
        Uuid id{};
        std::copy(std::begin(state.submeshId.data), std::end(state.submeshId.data), id.begin());
        current.push_back(id);
    }
    std::sort(current.begin(), current.end());
    uint32_t removed = 0;
    for (auto it = _submeshes.begin(); it != _submeshes.end();)
    {
        const XrVector3f offset = it->second.center - head;
        const bool insideBox = std::fabs(offset.x) <= kSnapshotExtents.width * 0.5f &&
                               std::fabs(offset.y) <= kSnapshotExtents.height * 0.5f &&
                               std::fabs(offset.z) <= kSnapshotExtents.depth * 0.5f;
        if (insideBox && !std::binary_search(current.begin(), current.end(), it->first))
        {
            it = _submeshes.erase(it);
            ++removed;
        }
        else
        {
            ++it;
        }
    }

    if (changed.empty() && removed == 0) return;
    if (!changed.empty() && !_fetch(snapshot.get(), changed)) return;
    _rebuild(planes);
    _stats.updateMilliseconds =
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start)
                    .count();
    LOGI("Mesh generation %llu: %u submeshes (+%u new, %zu updated, -%u), %u vertices, %u "
         "triangles; edge p10 %.1f / median %.1f / p90 %.1f cm; plane fit RMS %.1f mm, max %.1f "
         "mm over %u vertices; %.1f ms",
         static_cast<unsigned long long>(_stats.generation), _stats.submeshes, added,
         changed.size() - added, removed, _stats.vertices, _stats.triangles,
         _stats.edgeP10 * 100.0f, _stats.edgeMedian * 100.0f, _stats.edgeP90 * 100.0f,
         _stats.planeFitRms * 1000.0f, _stats.planeFitMax * 1000.0f, _stats.planeFitSamples,
         _stats.updateMilliseconds);
}

bool SceneMeshTracker::_fetch(XrSceneMeshSnapshotANDROID snapshot,
                              const std::vector<XrSceneSubmeshStateANDROID>& states)
{
    // Two-call idiom over all the changed submeshes at once: the counts first, then the data.
    std::vector<XrSceneSubmeshDataANDROID> data(states.size(),
                                                {XR_TYPE_SCENE_SUBMESH_DATA_ANDROID});
    for (size_t i = 0; i < states.size(); ++i) data[i].submeshId = states[i].submeshId;
    const auto dataCount = static_cast<uint32_t>(data.size());
    XrResult result = _xrGetSubmeshDataANDROID(snapshot, dataCount, data.data());
    if (XR_FAILED(result))
    {
        LOGE("xrGetSubmeshDataANDROID (counts) failed: %d", result);
        return false;
    }
    std::vector<std::vector<XrVector3f>> positions(data.size());
    std::vector<std::vector<uint8_t>> semantics(data.size());
    std::vector<std::vector<uint32_t>> indices(data.size());
    for (size_t i = 0; i < data.size(); ++i)
    {
        positions[i].resize(data[i].vertexCountOutput);
        semantics[i].resize(data[i].vertexCountOutput);
        indices[i].resize(data[i].indexCountOutput);
        data[i].vertexCapacityInput = data[i].vertexCountOutput;
        data[i].vertexPositions = positions[i].data();
        data[i].vertexNormals = nullptr;  // Normals are disabled on the tracker.
        data[i].vertexSemantics = semantics[i].data();
        data[i].indexCapacityInput = data[i].indexCountOutput;
        data[i].indices = indices[i].data();
    }
    result = _xrGetSubmeshDataANDROID(snapshot, dataCount, data.data());
    if (XR_FAILED(result))
    {
        LOGE("xrGetSubmeshDataANDROID failed: %d", result);
        return false;
    }

    for (size_t i = 0; i < states.size(); ++i)
    {
        const Mat4 pose = Mat4::fromPose(states[i].submeshPoseInBaseSpace);
        std::vector<XrVector3f>& points = positions[i];
        points.resize(data[i].vertexCountOutput);
        indices[i].resize(data[i].indexCountOutput);

        // The extension doesn't say whether positions are relative to the submesh pose or already
        // in the base space. Positions centred near the pose are in the base space; positions
        // centred near the origin are relative to the pose.
        XrVector3f centroid{};
        for (const XrVector3f& point : points) centroid = centroid + point;
        if (!points.empty()) centroid = centroid * (1.0f / static_cast<float>(points.size()));
        const XrVector3f posePosition = pose.position();
        const bool relative = length(centroid) < length(centroid - posePosition);
        if (!_loggedSpace && !points.empty())
        {
            LOGI("Scene mesh vertices are %s (centroid %.2f m from the origin, %.2f m from the "
                 "submesh pose)",
                 relative ? "relative to the submesh pose" : "in the base space", length(centroid),
                 length(centroid - posePosition));
            _loggedSpace = true;
        }
        if (relative)
        {
            for (XrVector3f& point : points)
            {
                point = pose.axis(0) * point.x + pose.axis(1) * point.y + pose.axis(2) * point.z +
                        posePosition;
            }
        }

        Uuid id{};
        std::copy(std::begin(states[i].submeshId.data), std::end(states[i].submeshId.data),
                  id.begin());
        Submesh& submesh = _submeshes[id];
        submesh.lastUpdatedTime = states[i].lastUpdatedTime;
        submesh.center = posePosition;
        submesh.positions = std::move(points);
        submesh.triangleIndices = std::move(indices[i]);
    }
    return true;
}

void SceneMeshTracker::_rebuild(const std::vector<Plane>& planes)
{
    _positions.clear();
    _lineIndices.clear();
    std::vector<float> edgeLengths;
    uint32_t triangles = 0;
    for (const auto& [id, submesh] : _submeshes)
    {
        const auto base = static_cast<uint32_t>(_positions.size());
        const auto vertexCount = static_cast<uint32_t>(submesh.positions.size());
        _positions.insert(_positions.end(), submesh.positions.begin(), submesh.positions.end());
        // Each triangle edge once: neighbouring triangles share theirs.
        std::unordered_set<uint64_t> edges;
        const auto addEdge = [&](uint32_t a, uint32_t b)
        {
            if (a >= vertexCount || b >= vertexCount) return;
            const uint64_t key = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
            if (!edges.insert(key).second) return;
            _lineIndices.push_back(base + a);
            _lineIndices.push_back(base + b);
            edgeLengths.push_back(length(submesh.positions[a] - submesh.positions[b]));
        };
        const std::vector<uint32_t>& t = submesh.triangleIndices;
        for (size_t i = 0; i + 2 < t.size(); i += 3)
        {
            addEdge(t[i], t[i + 1]);
            addEdge(t[i + 1], t[i + 2]);
            addEdge(t[i + 2], t[i]);
            ++triangles;
        }
    }

    // Precision against the planes.
    double squareSum = 0.0;
    float maxDistance = 0.0f;
    uint32_t samples = 0;
    for (const XrVector3f& point : _positions)
    {
        for (const Plane& plane : planes)
        {
            const XrVector3f offset = point - plane.center;
            const float distance = dot(offset, plane.normal);
            if (std::fabs(distance) > kPlaneFitReach) continue;
            if (std::fabs(dot(offset, plane.axisU)) > plane.halfU ||
                std::fabs(dot(offset, plane.axisV)) > plane.halfV)
            {
                continue;
            }
            squareSum += static_cast<double>(distance) * distance;
            maxDistance = std::max(maxDistance, std::fabs(distance));
            ++samples;
            break;  // One plane per vertex.
        }
    }

    ++_stats.generation;
    _stats.submeshes = static_cast<uint32_t>(_submeshes.size());
    _stats.vertices = static_cast<uint32_t>(_positions.size());
    _stats.triangles = triangles;
    _stats.edgeP10 = percentile(edgeLengths, 0.10f);
    _stats.edgeMedian = percentile(edgeLengths, 0.50f);
    _stats.edgeP90 = percentile(edgeLengths, 0.90f);
    _stats.planeFitSamples = samples;
    _stats.planeFitRms =
            samples > 0 ? static_cast<float>(std::sqrt(squareSum / static_cast<double>(samples)))
                        : 0.0f;
    _stats.planeFitMax = maxDistance;
}

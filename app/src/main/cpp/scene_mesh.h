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

// The environment mesh the runtime reconstructs (XR_ANDROID_scene_meshing), as a wireframe in
// world space, with figures to judge how coarse and how precise it is.
//
// The runtime splits the mesh into submeshes, each with a UUID and a lastUpdatedTime. Every
// kSnapshotInterval the tracker snapshots a box around the head and compares the submesh states
// with its cache: new UUIDs and newer lastUpdatedTimes are fetched, UUIDs missing although their
// box is inside the snapshot box are dropped, and the rest is kept. Any change bumps generation(),
// which tells the renderer to upload the wireframe again.

#include <openxr/openxr.h>

#include <array>
#include <cstdint>
#include <map>
#include <span>
#include <vector>

#include "handle_ptr.h"
#include "plane_tracker.h"

class SceneMeshStats
{
public:
    XrSceneMeshTrackingStateANDROID state = XR_SCENE_MESH_TRACKING_STATE_INITIALIZING_ANDROID;
    uint64_t generation = 0;
    uint32_t submeshes = 0;
    uint32_t vertices = 0;
    uint32_t triangles = 0;
    // Length of the wireframe's unique edges, in meters: how coarse the mesh is.
    float edgeP10 = 0.0f;
    float edgeMedian = 0.0f;
    float edgeP90 = 0.0f;
    // Distance of the mesh vertices lying on a detected plane (inside its rectangle, closer than
    // kPlaneFitReach) to that plane, in meters: how precise the mesh is against the planes.
    uint32_t planeFitSamples = 0;
    float planeFitRms = 0.0f;
    float planeFitMax = 0.0f;
    float updateMilliseconds = 0.0f;  // Duration of the last snapshot that changed the mesh.
};

class SceneMeshTracker
{
public:
    SceneMeshTracker() = default;
    SceneMeshTracker(const SceneMeshTracker&) = delete;
    SceneMeshTracker& operator=(const SceneMeshTracker&) = delete;

    // Loads the functions and creates the meshing tracker. Returns false (and logs why) if the
    // system can't mesh, or without the SCENE_UNDERSTANDING_FINE permission.
    bool initialize(XrInstance instance, XrSystemId systemId, XrSession session);

    // Snapshots a box around `head` in `worldSpace`, at most every kSnapshotInterval, and updates
    // the wireframe if a submesh changed. `planes` feed the precision figures.
    void update(XrSpace worldSpace, const XrVector3f& head, XrTime time,
                const std::vector<Plane>& planes);

    // Bumped on every change of the wireframe.
    uint64_t generation() const { return _stats.generation; }
    // The wireframe in world space: vertex positions and a line list of indices into them.
    std::span<const XrVector3f> positions() const { return _positions; }
    std::span<const uint32_t> lineIndices() const { return _lineIndices; }
    const SceneMeshStats& stats() const { return _stats; }

private:
    using Uuid = std::array<uint8_t, XR_UUID_SIZE>;

    // One submesh as last fetched, in world space.
    class Submesh
    {
    public:
        XrTime lastUpdatedTime = 0;
        XrVector3f center{};
        std::vector<XrVector3f> positions;
        std::vector<uint32_t> triangleIndices;
    };

    // Fetches the data of the submeshes in `states` from `snapshot` into the cache. Returns false
    // on failure.
    bool _fetch(XrSceneMeshSnapshotANDROID snapshot,
                const std::vector<XrSceneSubmeshStateANDROID>& states);
    // Rebuilds the wireframe and the figures from the cache.
    void _rebuild(const std::vector<Plane>& planes);

    bool _failed = false;  // ERROR tracking state: meshing stops.
    bool _loggedSpace = false;
    XrTime _lastSnapshotTime = 0;
    std::map<Uuid, Submesh> _submeshes;
    std::vector<XrVector3f> _positions;
    std::vector<uint32_t> _lineIndices;
    SceneMeshStats _stats{};

    XrSceneMeshingTrackerPtr _tracker;
    PFN_xrEnumerateSupportedSemanticLabelSetsANDROID _xrEnumerateSupportedSemanticLabelSetsANDROID =
            nullptr;
    PFN_xrCreateSceneMeshingTrackerANDROID _xrCreateSceneMeshingTrackerANDROID = nullptr;
    PFN_xrDestroySceneMeshingTrackerANDROID _xrDestroySceneMeshingTrackerANDROID = nullptr;
    PFN_xrCreateSceneMeshSnapshotANDROID _xrCreateSceneMeshSnapshotANDROID = nullptr;
    PFN_xrDestroySceneMeshSnapshotANDROID _xrDestroySceneMeshSnapshotANDROID = nullptr;
    PFN_xrGetAllSubmeshStatesANDROID _xrGetAllSubmeshStatesANDROID = nullptr;
    PFN_xrGetSubmeshDataANDROID _xrGetSubmeshDataANDROID = nullptr;
};

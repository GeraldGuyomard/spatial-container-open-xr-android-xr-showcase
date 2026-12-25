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
// The runtime splits the mesh into submeshes, each with a UUID and a lastUpdatedTime. Twice a
// second, a worker thread snapshots a box around the head and compares the submesh states with
// its cache: new UUIDs and newer lastUpdatedTimes are fetched, UUIDs missing although their box
// is inside the snapshot box are dropped, and the rest is kept. Any change publishes a new
// SceneMeshData with a higher generation, which tells the renderer to upload the wireframe again.
//
// Threads: the render thread calls request() and latest(); the UI thread may call stats(). Every
// OpenXR meshing call and all the geometry run on the worker. WebGPU is never touched here.

#include <openxr/openxr.h>

#include <array>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "handle_ptr.h"
#include "plane_tracker.h"
#include "scene.h"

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
    float updateMilliseconds = 0.0f;  // Worker time of the last snapshot that changed the mesh.
};

using SubmeshId = std::array<uint8_t, XR_UUID_SIZE>;

// One submesh's wireframe, in world space and in the GPU layout. Immutable once built: a new
// fetch builds a new one, with a higher revision.
class SubmeshGeometry
{
public:
    uint64_t revision = 0;
    std::vector<Vertex> vertices;       // White: the draw's tint gives the colour.
    std::vector<uint32_t> lineIndices;  // Line list into this submesh's vertices.
};

// One published mesh. Immutable once published: the render thread keeps it for as long as it
// uploads from it. Unchanged submeshes share their geometry with the previous generation.
class SceneMeshData
{
public:
    uint64_t generation = 0;
    std::map<SubmeshId, std::shared_ptr<const SubmeshGeometry>> submeshes;
};

class SceneMeshTracker
{
public:
    SceneMeshTracker() = default;
    SceneMeshTracker(const SceneMeshTracker&) = delete;
    SceneMeshTracker& operator=(const SceneMeshTracker&) = delete;
    // Stops and joins the worker before the tracker handle goes.
    ~SceneMeshTracker();

    // Loads the functions, creates the meshing tracker and starts the worker. Returns false (and
    // logs why) if the system can't mesh, or without the SCENE_UNDERSTANDING_FINE permission.
    bool initialize(XrInstance instance, XrSystemId systemId, XrSession session);

    // Render thread, every frame: the latest head position, display time and planes for the
    // next snapshot. Replaces a request the worker hasn't taken yet; never waits for the worker.
    void request(XrSpace worldSpace, const XrVector3f& head, XrTime time,
                 const std::vector<Plane>& planes);

    // The last published wireframe, or null before the first one.
    std::shared_ptr<const SceneMeshData> latest() const;
    // The current state and figures; safe from any thread.
    SceneMeshStats stats() const;

private:
    // One submesh as last fetched.
    class Submesh
    {
    public:
        XrTime lastUpdatedTime = 0;
        XrVector3f center{};
        uint32_t triangles = 0;
        std::vector<float> edgeLengths;  // Of its unique edges, in meters.
        std::shared_ptr<const SubmeshGeometry> geometry;
    };

    class Request
    {
    public:
        XrSpace worldSpace = XR_NULL_HANDLE;
        XrVector3f head{};
        XrTime time = 0;
        std::vector<Plane> planes;
    };

    // Worker thread.
    void _run();
    // Takes one snapshot for `request` and publishes the result if the mesh or its state changed.
    void _snapshot(const Request& request);
    // Fetches the data of the submeshes in `states` from `snapshot` into the cache. Returns false
    // on failure.
    bool _fetch(XrSceneMeshSnapshotANDROID snapshot,
                const std::vector<XrSceneSubmeshStateANDROID>& states);
    // Publishes the cache's geometry and computes the figures.
    std::shared_ptr<SceneMeshData> _rebuild(const std::vector<Plane>& planes);
    void _publish(std::shared_ptr<const SceneMeshData> data);

    // Worker only.
    bool _failed = false;  // ERROR tracking state: meshing stops.
    bool _loggedSpace = false;
    std::map<SubmeshId, Submesh> _submeshes;
    uint64_t _nextRevision = 1;
    SceneMeshStats _workerStats{};

    // Render thread -> worker.
    std::mutex _requestMutex;
    std::condition_variable _requestChanged;
    Request _request{};
    bool _hasRequest = false;
    bool _stop = false;

    // Worker -> render and UI threads.
    mutable std::mutex _publishMutex;
    std::shared_ptr<const SceneMeshData> _published;
    SceneMeshStats _publishedStats{};

    std::thread _worker;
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

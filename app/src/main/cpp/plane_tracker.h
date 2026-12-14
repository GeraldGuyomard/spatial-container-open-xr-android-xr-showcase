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

// Horizontal plane detection with XR_EXT_spatial_entity + XR_EXT_spatial_plane_tracking.
//
// A spatial context with the plane-tracking capability is created asynchronously (XR_EXT_future).
// Whenever the runtime recommends it (XR_TYPE_EVENT_DATA_SPATIAL_DISCOVERY_RECOMMENDED_EXT), and
// at least every few seconds, a discovery snapshot is taken in the app's world space. The tracked
// planes facing up become the current plane list. Everything runs on the render thread.

#include <openxr/openxr.h>

#include <array>
#include <vector>

#include "handle_ptr.h"

// The extensions the tracker needs; XrApp enables them when the runtime offers all three.
inline constexpr std::array<const char*, 3> kPlaneTrackingExtensions{
        XR_EXT_FUTURE_EXTENSION_NAME,
        XR_EXT_SPATIAL_ENTITY_EXTENSION_NAME,
        XR_EXT_SPATIAL_PLANE_TRACKING_EXTENSION_NAME,
};

// A horizontal rectangle in world space.
class Plane
{
public:
    XrVector3f center{};
    XrVector3f normal{};  // Unit, pointing up.
    // Unit vectors along the rectangle's sides, and the half lengths along them.
    XrVector3f axisU{};
    XrVector3f axisV{};
    float halfU = 0.0f;
    float halfV = 0.0f;
};

class PlaneHit
{
public:
    XrVector3f point{};
    XrVector3f normal{};
    float distance = 0.0f;  // Along the ray, in meters.
};

class PlaneTracker
{
public:
    PlaneTracker() = default;
    ~PlaneTracker();
    PlaneTracker(const PlaneTracker&) = delete;
    PlaneTracker& operator=(const PlaneTracker&) = delete;

    // Loads the functions and starts creating the spatial context. Returns false (and logs why)
    // if the system can't track planes.
    bool Initialize(XrInstance instance, XrSystemId systemId, XrSession session);

    // Routes XR_TYPE_EVENT_DATA_SPATIAL_DISCOVERY_RECOMMENDED_EXT.
    void OnDiscoveryRecommended(XrSpatialContextEXT context);

    // Advances the pending asynchronous operations; snapshots are taken in `worldSpace` at `time`.
    void Update(XrSpace worldSpace, XrTime time);

    const std::vector<Plane>& planes() const { return planes_; }

    // Nearest hit of the ray on a plane, if any. `direction` must be unit length.
    bool Raycast(const XrVector3f& origin, const XrVector3f& direction, PlaneHit* hit) const;

private:
    bool PollFuture(XrFutureEXT future) const;
    void CancelFuture(XrFutureEXT* future) const;
    void StartDiscovery();
    void CompleteDiscovery(XrSpace worldSpace, XrTime time);
    void ReadPlanes(XrSpatialSnapshotEXT snapshot);

    XrInstance instance_ = XR_NULL_HANDLE;
    XrSession session_ = XR_NULL_HANDLE;
    XrFutureEXT contextFuture_ = XR_NULL_FUTURE_EXT;
    XrFutureEXT discoveryFuture_ = XR_NULL_FUTURE_EXT;
    XrSpatialContextPtr context_;
    bool discoveryWanted_ = true;  // A first discovery as soon as the context exists.
    XrTime lastDiscoveryTime_ = 0;
    std::vector<Plane> planes_;
    bool loggedAxes_ = false;

    PFN_xrPollFutureEXT xrPollFutureEXT_ = nullptr;
    PFN_xrCancelFutureEXT xrCancelFutureEXT_ = nullptr;
    PFN_xrEnumerateSpatialCapabilitiesEXT xrEnumerateSpatialCapabilitiesEXT_ = nullptr;
    PFN_xrCreateSpatialContextAsyncEXT xrCreateSpatialContextAsyncEXT_ = nullptr;
    PFN_xrCreateSpatialContextCompleteEXT xrCreateSpatialContextCompleteEXT_ = nullptr;
    PFN_xrDestroySpatialContextEXT xrDestroySpatialContextEXT_ = nullptr;
    PFN_xrCreateSpatialDiscoverySnapshotAsyncEXT xrCreateSpatialDiscoverySnapshotAsyncEXT_ =
            nullptr;
    PFN_xrCreateSpatialDiscoverySnapshotCompleteEXT xrCreateSpatialDiscoverySnapshotCompleteEXT_ =
            nullptr;
    PFN_xrQuerySpatialComponentDataEXT xrQuerySpatialComponentDataEXT_ = nullptr;
    PFN_xrDestroySpatialSnapshotEXT xrDestroySpatialSnapshotEXT_ = nullptr;
};

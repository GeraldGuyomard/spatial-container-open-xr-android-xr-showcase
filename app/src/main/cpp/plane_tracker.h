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

// Horizontal and vertical plane detection with XR_EXT_spatial_entity +
// XR_EXT_spatial_plane_tracking.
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

// A horizontal or vertical rectangle in world space.
class Plane
{
public:
    enum class Orientation
    {
        Horizontal,  // Facing up: floors, tables.
        Vertical,    // Walls, doors, cupboard fronts.
    };

    Orientation orientation = Orientation::Horizontal;
    XrVector3f center{};
    XrVector3f normal{};  // Unit; pointing up for a horizontal plane.
    // Unit vectors along the rectangle's sides, and the half lengths along them.
    XrVector3f axisU{};
    XrVector3f axisV{};
    float halfU = 0.0f;
    float halfV = 0.0f;
};

class PlaneHit
{
public:
    Plane::Orientation orientation = Plane::Orientation::Horizontal;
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
    // if the system can't track planes. With `subsumedByEnabled` (XrApp enabled
    // XR_ANDROID_spatial_component_subsumed_by), discovery leaves out planes merged into another.
    bool initialize(XrInstance instance, XrSystemId systemId, XrSession session,
                    bool subsumedByEnabled);

    // Routes XR_TYPE_EVENT_DATA_SPATIAL_DISCOVERY_RECOMMENDED_EXT.
    void onDiscoveryRecommended(XrSpatialContextEXT context);

    // Advances the pending asynchronous operations; snapshots are taken in `worldSpace` at `time`.
    void update(XrSpace worldSpace, XrTime time);

    const std::vector<Plane>& planes() const { return _planes; }

    // Nearest hit of the ray on a plane, if any. `direction` must be unit length.
    bool raycast(const XrVector3f& origin, const XrVector3f& direction, PlaneHit* hit) const;

private:
    bool _pollFuture(XrFutureEXT future) const;
    void _cancelFuture(XrFutureEXT* future) const;
    void _startDiscovery();
    void _completeDiscovery(XrSpace worldSpace, XrTime time);
    void _readPlanes(XrSpatialSnapshotEXT snapshot);

    XrInstance _instance = XR_NULL_HANDLE;
    XrSession _session = XR_NULL_HANDLE;
    XrFutureEXT _contextFuture = XR_NULL_FUTURE_EXT;
    XrFutureEXT _discoveryFuture = XR_NULL_FUTURE_EXT;
    XrSpatialContextPtr _context;
    bool _discoveryWanted = true;  // A first discovery as soon as the context exists.
    XrTime _lastDiscoveryTime = 0;
    std::vector<Plane> _planes;
    // Discovery chains XrSpatialDiscoveryUniqueEntitiesFilterANDROID.
    bool _uniqueEntities = false;

    PFN_xrPollFutureEXT _xrPollFutureEXT = nullptr;
    PFN_xrCancelFutureEXT _xrCancelFutureEXT = nullptr;
    PFN_xrEnumerateSpatialCapabilitiesEXT _xrEnumerateSpatialCapabilitiesEXT = nullptr;
    PFN_xrEnumerateSpatialCapabilityComponentTypesEXT
            _xrEnumerateSpatialCapabilityComponentTypesEXT = nullptr;
    PFN_xrCreateSpatialContextAsyncEXT _xrCreateSpatialContextAsyncEXT = nullptr;
    PFN_xrCreateSpatialContextCompleteEXT _xrCreateSpatialContextCompleteEXT = nullptr;
    PFN_xrDestroySpatialContextEXT _xrDestroySpatialContextEXT = nullptr;
    PFN_xrCreateSpatialDiscoverySnapshotAsyncEXT _xrCreateSpatialDiscoverySnapshotAsyncEXT =
            nullptr;
    PFN_xrCreateSpatialDiscoverySnapshotCompleteEXT _xrCreateSpatialDiscoverySnapshotCompleteEXT =
            nullptr;
    PFN_xrQuerySpatialComponentDataEXT _xrQuerySpatialComponentDataEXT = nullptr;
    PFN_xrDestroySpatialSnapshotEXT _xrDestroySpatialSnapshotEXT = nullptr;
};

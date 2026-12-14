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

#include "plane_tracker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include "log.h"
#include "xr_math.h"

namespace
{

// Discovery runs on the runtime's recommendation, and at least this often.
constexpr XrTime kRediscoverNs = 3'000'000'000LL;
// A plane counts as horizontal and facing up when its normal is within ~25 degrees of +Y, and as
// vertical when its normal is within ~17 degrees of the horizontal.
constexpr float kMinUpDot = 0.9f;
constexpr float kMaxVerticalUpDot = 0.3f;

constexpr std::array<XrSpatialComponentTypeEXT, 2> kComponents{
        XR_SPATIAL_COMPONENT_TYPE_BOUNDED_2D_EXT,
        XR_SPATIAL_COMPONENT_TYPE_PLANE_ALIGNMENT_EXT,
};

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

}  // namespace

PlaneTracker::~PlaneTracker()
{
    _cancelFuture(&_discoveryFuture);
    _cancelFuture(&_contextFuture);
    // _context is destroyed by its deleter.
}

bool PlaneTracker::initialize(XrInstance instance, XrSystemId systemId, XrSession session,
                              bool subsumedByEnabled)
{
    _instance = instance;
    _session = session;
    if (!load(instance, "xrPollFutureEXT", &_xrPollFutureEXT) ||
        !load(instance, "xrCancelFutureEXT", &_xrCancelFutureEXT) ||
        !load(instance, "xrEnumerateSpatialCapabilitiesEXT", &_xrEnumerateSpatialCapabilitiesEXT) ||
        !load(instance, "xrEnumerateSpatialCapabilityComponentTypesEXT",
              &_xrEnumerateSpatialCapabilityComponentTypesEXT) ||
        !load(instance, "xrCreateSpatialContextAsyncEXT", &_xrCreateSpatialContextAsyncEXT) ||
        !load(instance, "xrCreateSpatialContextCompleteEXT", &_xrCreateSpatialContextCompleteEXT) ||
        !load(instance, "xrDestroySpatialContextEXT", &_xrDestroySpatialContextEXT) ||
        !load(instance, "xrCreateSpatialDiscoverySnapshotAsyncEXT",
              &_xrCreateSpatialDiscoverySnapshotAsyncEXT) ||
        !load(instance, "xrCreateSpatialDiscoverySnapshotCompleteEXT",
              &_xrCreateSpatialDiscoverySnapshotCompleteEXT) ||
        !load(instance, "xrQuerySpatialComponentDataEXT", &_xrQuerySpatialComponentDataEXT) ||
        !load(instance, "xrDestroySpatialSnapshotEXT", &_xrDestroySpatialSnapshotEXT))
    {
        return false;
    }

    uint32_t count = 0;
    if (XR_FAILED(_xrEnumerateSpatialCapabilitiesEXT(instance, systemId, 0, &count, nullptr)))
    {
        LOGE("xrEnumerateSpatialCapabilitiesEXT failed");
        return false;
    }
    std::vector<XrSpatialCapabilityEXT> capabilities(count);
    _xrEnumerateSpatialCapabilitiesEXT(instance, systemId, count, &count, capabilities.data());
    LOGI("Spatial capabilities offered: %u", count);
    for (XrSpatialCapabilityEXT capability : capabilities) LOGI("  capability %d", capability);
    if (std::find(capabilities.begin(), capabilities.end(),
                  XR_SPATIAL_CAPABILITY_PLANE_TRACKING_EXT) == capabilities.end())
    {
        LOGE("Plane tracking is not offered: planes are off");
        return false;
    }

    // When the runtime finds that two planes are the same surface, it keeps both entities and
    // marks one as subsumed by the other, with identical pose and extents: drawn, they stack up
    // exactly. With XR_ANDROID_spatial_component_subsumed_by, enable that component and let
    // discovery leave the subsumed planes out.
    std::vector<XrSpatialComponentTypeEXT> components(kComponents.begin(), kComponents.end());
    if (subsumedByEnabled)
    {
        XrSpatialCapabilityComponentTypesEXT supported{
                XR_TYPE_SPATIAL_CAPABILITY_COMPONENT_TYPES_EXT};
        _xrEnumerateSpatialCapabilityComponentTypesEXT(
                instance, systemId, XR_SPATIAL_CAPABILITY_PLANE_TRACKING_EXT, &supported);
        std::vector<XrSpatialComponentTypeEXT> types(supported.componentTypeCountOutput);
        supported.componentTypeCapacityInput = static_cast<uint32_t>(types.size());
        supported.componentTypes = types.data();
        _xrEnumerateSpatialCapabilityComponentTypesEXT(
                instance, systemId, XR_SPATIAL_CAPABILITY_PLANE_TRACKING_EXT, &supported);
        _uniqueEntities = std::find(types.begin(), types.end(),
                                    XR_SPATIAL_COMPONENT_TYPE_SUBSUMED_BY_ANDROID) != types.end();
        if (_uniqueEntities) components.push_back(XR_SPATIAL_COMPONENT_TYPE_SUBSUMED_BY_ANDROID);
    }
    LOGI("Merged planes: %s",
         _uniqueEntities ? "left out by discovery (subsumed_by)" : "dropped as exact duplicates");

    XrSpatialCapabilityConfigurationPlaneTrackingEXT planeConfig{
            XR_TYPE_SPATIAL_CAPABILITY_CONFIGURATION_PLANE_TRACKING_EXT};
    planeConfig.capability = XR_SPATIAL_CAPABILITY_PLANE_TRACKING_EXT;
    planeConfig.enabledComponentCount = static_cast<uint32_t>(components.size());
    planeConfig.enabledComponents = components.data();
    const std::array<const XrSpatialCapabilityConfigurationBaseHeaderEXT*, 1> configs{
            reinterpret_cast<const XrSpatialCapabilityConfigurationBaseHeaderEXT*>(&planeConfig)};
    XrSpatialContextCreateInfoEXT createInfo{XR_TYPE_SPATIAL_CONTEXT_CREATE_INFO_EXT};
    createInfo.capabilityConfigCount = static_cast<uint32_t>(configs.size());
    createInfo.capabilityConfigs = configs.data();
    const XrResult result = _xrCreateSpatialContextAsyncEXT(session, &createInfo, &_contextFuture);
    if (XR_FAILED(result))
    {
        // Typically XR_ERROR_PERMISSION_INSUFFICIENT without SCENE_UNDERSTANDING_COARSE.
        LOGE("xrCreateSpatialContextAsyncEXT failed: %d: planes are off", result);
        _contextFuture = XR_NULL_FUTURE_EXT;
        return false;
    }
    LOGI("Creating the plane-tracking spatial context");
    return true;
}

bool PlaneTracker::_pollFuture(XrFutureEXT future) const
{
    XrFuturePollInfoEXT pollInfo{XR_TYPE_FUTURE_POLL_INFO_EXT};
    pollInfo.future = future;
    XrFuturePollResultEXT pollResult{XR_TYPE_FUTURE_POLL_RESULT_EXT};
    return XR_SUCCEEDED(_xrPollFutureEXT(_instance, &pollInfo, &pollResult)) &&
           pollResult.state == XR_FUTURE_STATE_READY_EXT;
}

void PlaneTracker::_cancelFuture(XrFutureEXT* future) const
{
    if (*future == XR_NULL_FUTURE_EXT || _xrCancelFutureEXT == nullptr) return;
    XrFutureCancelInfoEXT cancelInfo{XR_TYPE_FUTURE_CANCEL_INFO_EXT};
    cancelInfo.future = *future;
    _xrCancelFutureEXT(_instance, &cancelInfo);
    *future = XR_NULL_FUTURE_EXT;
}

void PlaneTracker::onDiscoveryRecommended(XrSpatialContextEXT context)
{
    if (_context && context == _context.get()) _discoveryWanted = true;
}

void PlaneTracker::update(XrSpace worldSpace, XrTime time)
{
    if (_contextFuture != XR_NULL_FUTURE_EXT)
    {
        if (!_pollFuture(_contextFuture)) return;
        XrCreateSpatialContextCompletionEXT completion{
                XR_TYPE_CREATE_SPATIAL_CONTEXT_COMPLETION_EXT};
        const XrResult result =
                _xrCreateSpatialContextCompleteEXT(_session, _contextFuture, &completion);
        _contextFuture = XR_NULL_FUTURE_EXT;
        if (XR_FAILED(result) || XR_FAILED(completion.futureResult))
        {
            LOGE("Spatial context creation failed: %d / %d: planes are off", result,
                 completion.futureResult);
            return;
        }
        _context = XrSpatialContextPtr(completion.spatialContext,
                                       XrSpatialContextDeleter{_xrDestroySpatialContextEXT});
        LOGI("Plane-tracking spatial context created");
    }
    if (_context == nullptr) return;

    if (_discoveryFuture != XR_NULL_FUTURE_EXT)
    {
        if (_pollFuture(_discoveryFuture)) _completeDiscovery(worldSpace, time);
        return;
    }
    if (_discoveryWanted || time - _lastDiscoveryTime > kRediscoverNs)
    {
        _lastDiscoveryTime = time;
        _startDiscovery();
    }
}

void PlaneTracker::_startDiscovery()
{
    _discoveryWanted = false;
    XrSpatialDiscoverySnapshotCreateInfoEXT createInfo{
            XR_TYPE_SPATIAL_DISCOVERY_SNAPSHOT_CREATE_INFO_EXT};
    createInfo.componentTypeCount = static_cast<uint32_t>(kComponents.size());
    createInfo.componentTypes = kComponents.data();
    // Only planes not merged into another. The component list must not name SUBSUMED_BY then.
    XrSpatialDiscoveryUniqueEntitiesFilterANDROID uniqueFilter{
            XR_TYPE_SPATIAL_DISCOVERY_UNIQUE_ENTITIES_FILTER_ANDROID};
    if (_uniqueEntities) createInfo.next = &uniqueFilter;
    const XrResult result = _xrCreateSpatialDiscoverySnapshotAsyncEXT(_context.get(), &createInfo,
                                                                      &_discoveryFuture);
    if (XR_FAILED(result))
    {
        LOGE("xrCreateSpatialDiscoverySnapshotAsyncEXT failed: %d", result);
        _discoveryFuture = XR_NULL_FUTURE_EXT;
    }
}

void PlaneTracker::_completeDiscovery(XrSpace worldSpace, XrTime time)
{
    XrCreateSpatialDiscoverySnapshotCompletionInfoEXT completionInfo{
            XR_TYPE_CREATE_SPATIAL_DISCOVERY_SNAPSHOT_COMPLETION_INFO_EXT};
    completionInfo.baseSpace = worldSpace;
    completionInfo.time = time;
    completionInfo.future = _discoveryFuture;
    XrCreateSpatialDiscoverySnapshotCompletionEXT completion{
            XR_TYPE_CREATE_SPATIAL_DISCOVERY_SNAPSHOT_COMPLETION_EXT};
    const XrResult result = _xrCreateSpatialDiscoverySnapshotCompleteEXT(
            _context.get(), &completionInfo, &completion);
    _discoveryFuture = XR_NULL_FUTURE_EXT;
    if (XR_FAILED(result) || XR_FAILED(completion.futureResult))
    {
        LOGE("Discovery snapshot failed: %d / %d", result, completion.futureResult);
        return;
    }
    XrSpatialSnapshotPtr snapshot(completion.snapshot,
                                  XrSpatialSnapshotDeleter{_xrDestroySpatialSnapshotEXT});
    _readPlanes(snapshot.get());
}

void PlaneTracker::_readPlanes(XrSpatialSnapshotEXT snapshot)
{
    XrSpatialComponentDataQueryConditionEXT condition{
            XR_TYPE_SPATIAL_COMPONENT_DATA_QUERY_CONDITION_EXT};
    condition.componentTypeCount = static_cast<uint32_t>(kComponents.size());
    condition.componentTypes = kComponents.data();

    // Two-call idiom: the entity count first, then the data.
    XrSpatialComponentDataQueryResultEXT queryResult{
            XR_TYPE_SPATIAL_COMPONENT_DATA_QUERY_RESULT_EXT};
    XrResult result = _xrQuerySpatialComponentDataEXT(snapshot, &condition, &queryResult);
    if (XR_FAILED(result))
    {
        LOGE("xrQuerySpatialComponentDataEXT (count) failed: %d", result);
        return;
    }
    const uint32_t count = queryResult.entityIdCountOutput;
    std::vector<XrSpatialEntityIdEXT> ids(count);
    std::vector<XrSpatialEntityTrackingStateEXT> states(count);
    std::vector<XrSpatialBounded2DDataEXT> bounds(count);
    std::vector<XrSpatialPlaneAlignmentEXT> alignments(count);

    XrSpatialComponentPlaneAlignmentListEXT alignmentList{
            XR_TYPE_SPATIAL_COMPONENT_PLANE_ALIGNMENT_LIST_EXT};
    alignmentList.planeAlignmentCount = count;
    alignmentList.planeAlignments = alignments.data();
    XrSpatialComponentBounded2DListEXT boundsList{XR_TYPE_SPATIAL_COMPONENT_BOUNDED_2D_LIST_EXT};
    boundsList.next = &alignmentList;
    boundsList.boundCount = count;
    boundsList.bounds = bounds.data();
    queryResult = {XR_TYPE_SPATIAL_COMPONENT_DATA_QUERY_RESULT_EXT};
    queryResult.next = &boundsList;
    queryResult.entityIdCapacityInput = count;
    queryResult.entityIds = ids.data();
    queryResult.entityStateCapacityInput = count;
    queryResult.entityStates = states.data();
    if (count > 0)
    {
        result = _xrQuerySpatialComponentDataEXT(snapshot, &condition, &queryResult);
        if (XR_FAILED(result))
        {
            LOGE("xrQuerySpatialComponentDataEXT failed: %d", result);
            return;
        }
    }

    std::vector<Plane> planes;
    const XrVector3f up = {0.0f, 1.0f, 0.0f};  // The LOCAL world space is gravity-aligned.
    for (uint32_t i = 0; i < count; ++i)
    {
        if (states[i] != XR_SPATIAL_ENTITY_TRACKING_STATE_TRACKING_EXT) continue;
        // The rectangle spans the X (width) and Y (height) axes of its center pose; Z is the
        // normal.
        const Mat4 pose = Mat4::fromPose(bounds[i].center);
        XrVector3f normal = pose.axis(2);
        Plane::Orientation orientation = Plane::Orientation::Horizontal;
        if (alignments[i] == XR_SPATIAL_PLANE_ALIGNMENT_HORIZONTAL_UPWARD_EXT)
        {
            if (dot(normal, up) < 0.0f) normal = normal * -1.0f;
            if (dot(normal, up) < kMinUpDot) continue;
        }
        else if (alignments[i] == XR_SPATIAL_PLANE_ALIGNMENT_VERTICAL_EXT)
        {
            if (std::fabs(dot(normal, up)) > kMaxVerticalUpDot) continue;
            orientation = Plane::Orientation::Vertical;
        }
        else
        {
            continue;  // Ceilings and arbitrary slopes.
        }
        // Without the filter, a subsumed plane repeats the data of the plane that subsumes it.
        const auto sameAs = [&](const Plane& other)
        {
            return length(other.center - pose.position()) < 1e-3f &&
                   std::fabs(other.halfU - bounds[i].extents.width * 0.5f) < 1e-3f &&
                   std::fabs(other.halfV - bounds[i].extents.height * 0.5f) < 1e-3f;
        };
        if (std::any_of(planes.begin(), planes.end(), sameAs)) continue;

        Plane plane{};
        plane.orientation = orientation;
        plane.center = pose.position();
        plane.normal = normal;
        plane.axisU = pose.axis(0);
        plane.axisV = pose.axis(1);
        plane.halfU = bounds[i].extents.width * 0.5f;
        plane.halfV = bounds[i].extents.height * 0.5f;
        planes.push_back(plane);
    }
    if (planes.size() != _planes.size())
    {
        const auto vertical =
                std::count_if(planes.begin(), planes.end(),
                              [](const Plane& plane)
                              {
                                  return plane.orientation == Plane::Orientation::Vertical;
                              });
        LOGI("Planes: %zu horizontal, %zu vertical (of %u entities)",
             planes.size() - static_cast<size_t>(vertical), static_cast<size_t>(vertical), count);
    }
    _planes = std::move(planes);
}

bool PlaneTracker::raycast(const XrVector3f& origin, const XrVector3f& direction,
                           PlaneHit* hit) const
{
    bool found = false;
    for (const Plane& plane : _planes)
    {
        const float denominator = dot(direction, plane.normal);
        if (std::fabs(denominator) < 1e-4f) continue;  // Parallel to the plane.
        const float t = dot(plane.center - origin, plane.normal) / denominator;
        if (t <= 0.0f || (found && t >= hit->distance)) continue;
        const XrVector3f point = origin + direction * t;
        const XrVector3f local = point - plane.center;
        if (std::fabs(dot(local, plane.axisU)) > plane.halfU ||
            std::fabs(dot(local, plane.axisV)) > plane.halfV)
        {
            continue;
        }
        *hit = {plane.orientation, point, plane.normal, t};
        found = true;
    }
    return found;
}

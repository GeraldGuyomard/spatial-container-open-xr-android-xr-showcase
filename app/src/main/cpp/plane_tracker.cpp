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
// A plane counts as horizontal and facing up when its normal is within ~25 degrees of +Y.
constexpr float kMinUpDot = 0.9f;

constexpr std::array<XrSpatialComponentTypeEXT, 2> kComponents{
        XR_SPATIAL_COMPONENT_TYPE_BOUNDED_2D_EXT,
        XR_SPATIAL_COMPONENT_TYPE_PLANE_ALIGNMENT_EXT,
};

template <typename T>
bool Load(XrInstance instance, const char* name, T* function)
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
    CancelFuture(&discoveryFuture_);
    CancelFuture(&contextFuture_);
    // context_ is destroyed by its deleter.
}

bool PlaneTracker::Initialize(XrInstance instance, XrSystemId systemId, XrSession session)
{
    instance_ = instance;
    session_ = session;
    if (!Load(instance, "xrPollFutureEXT", &xrPollFutureEXT_) ||
        !Load(instance, "xrCancelFutureEXT", &xrCancelFutureEXT_) ||
        !Load(instance, "xrEnumerateSpatialCapabilitiesEXT", &xrEnumerateSpatialCapabilitiesEXT_) ||
        !Load(instance, "xrCreateSpatialContextAsyncEXT", &xrCreateSpatialContextAsyncEXT_) ||
        !Load(instance, "xrCreateSpatialContextCompleteEXT", &xrCreateSpatialContextCompleteEXT_) ||
        !Load(instance, "xrDestroySpatialContextEXT", &xrDestroySpatialContextEXT_) ||
        !Load(instance, "xrCreateSpatialDiscoverySnapshotAsyncEXT",
              &xrCreateSpatialDiscoverySnapshotAsyncEXT_) ||
        !Load(instance, "xrCreateSpatialDiscoverySnapshotCompleteEXT",
              &xrCreateSpatialDiscoverySnapshotCompleteEXT_) ||
        !Load(instance, "xrQuerySpatialComponentDataEXT", &xrQuerySpatialComponentDataEXT_) ||
        !Load(instance, "xrDestroySpatialSnapshotEXT", &xrDestroySpatialSnapshotEXT_))
    {
        return false;
    }

    uint32_t count = 0;
    if (XR_FAILED(xrEnumerateSpatialCapabilitiesEXT_(instance, systemId, 0, &count, nullptr)))
    {
        LOGE("xrEnumerateSpatialCapabilitiesEXT failed");
        return false;
    }
    std::vector<XrSpatialCapabilityEXT> capabilities(count);
    xrEnumerateSpatialCapabilitiesEXT_(instance, systemId, count, &count, capabilities.data());
    LOGI("Spatial capabilities offered: %u", count);
    for (XrSpatialCapabilityEXT capability : capabilities) LOGI("  capability %d", capability);
    if (std::find(capabilities.begin(), capabilities.end(),
                  XR_SPATIAL_CAPABILITY_PLANE_TRACKING_EXT) == capabilities.end())
    {
        LOGE("Plane tracking is not offered: planes are off");
        return false;
    }

    XrSpatialCapabilityConfigurationPlaneTrackingEXT planeConfig{
            XR_TYPE_SPATIAL_CAPABILITY_CONFIGURATION_PLANE_TRACKING_EXT};
    planeConfig.capability = XR_SPATIAL_CAPABILITY_PLANE_TRACKING_EXT;
    planeConfig.enabledComponentCount = static_cast<uint32_t>(kComponents.size());
    planeConfig.enabledComponents = kComponents.data();
    const std::array<const XrSpatialCapabilityConfigurationBaseHeaderEXT*, 1> configs{
            reinterpret_cast<const XrSpatialCapabilityConfigurationBaseHeaderEXT*>(&planeConfig)};
    XrSpatialContextCreateInfoEXT createInfo{XR_TYPE_SPATIAL_CONTEXT_CREATE_INFO_EXT};
    createInfo.capabilityConfigCount = static_cast<uint32_t>(configs.size());
    createInfo.capabilityConfigs = configs.data();
    const XrResult result = xrCreateSpatialContextAsyncEXT_(session, &createInfo, &contextFuture_);
    if (XR_FAILED(result))
    {
        // Typically XR_ERROR_PERMISSION_INSUFFICIENT without SCENE_UNDERSTANDING_COARSE.
        LOGE("xrCreateSpatialContextAsyncEXT failed: %d: planes are off", result);
        contextFuture_ = XR_NULL_FUTURE_EXT;
        return false;
    }
    LOGI("Creating the plane-tracking spatial context");
    return true;
}

bool PlaneTracker::PollFuture(XrFutureEXT future) const
{
    XrFuturePollInfoEXT pollInfo{XR_TYPE_FUTURE_POLL_INFO_EXT};
    pollInfo.future = future;
    XrFuturePollResultEXT pollResult{XR_TYPE_FUTURE_POLL_RESULT_EXT};
    return XR_SUCCEEDED(xrPollFutureEXT_(instance_, &pollInfo, &pollResult)) &&
           pollResult.state == XR_FUTURE_STATE_READY_EXT;
}

void PlaneTracker::CancelFuture(XrFutureEXT* future) const
{
    if (*future == XR_NULL_FUTURE_EXT || xrCancelFutureEXT_ == nullptr) return;
    XrFutureCancelInfoEXT cancelInfo{XR_TYPE_FUTURE_CANCEL_INFO_EXT};
    cancelInfo.future = *future;
    xrCancelFutureEXT_(instance_, &cancelInfo);
    *future = XR_NULL_FUTURE_EXT;
}

void PlaneTracker::OnDiscoveryRecommended(XrSpatialContextEXT context)
{
    if (context_ && context == context_.get()) discoveryWanted_ = true;
}

void PlaneTracker::Update(XrSpace worldSpace, XrTime time)
{
    if (contextFuture_ != XR_NULL_FUTURE_EXT)
    {
        if (!PollFuture(contextFuture_)) return;
        XrCreateSpatialContextCompletionEXT completion{
                XR_TYPE_CREATE_SPATIAL_CONTEXT_COMPLETION_EXT};
        const XrResult result =
                xrCreateSpatialContextCompleteEXT_(session_, contextFuture_, &completion);
        contextFuture_ = XR_NULL_FUTURE_EXT;
        if (XR_FAILED(result) || XR_FAILED(completion.futureResult))
        {
            LOGE("Spatial context creation failed: %d / %d: planes are off", result,
                 completion.futureResult);
            return;
        }
        context_ = XrSpatialContextPtr(completion.spatialContext,
                                       XrSpatialContextDeleter{xrDestroySpatialContextEXT_});
        LOGI("Plane-tracking spatial context created");
    }
    if (context_ == nullptr) return;

    if (discoveryFuture_ != XR_NULL_FUTURE_EXT)
    {
        if (PollFuture(discoveryFuture_)) CompleteDiscovery(worldSpace, time);
        return;
    }
    if (discoveryWanted_ || time - lastDiscoveryTime_ > kRediscoverNs)
    {
        lastDiscoveryTime_ = time;
        StartDiscovery();
    }
}

void PlaneTracker::StartDiscovery()
{
    discoveryWanted_ = false;
    XrSpatialDiscoverySnapshotCreateInfoEXT createInfo{
            XR_TYPE_SPATIAL_DISCOVERY_SNAPSHOT_CREATE_INFO_EXT};
    createInfo.componentTypeCount = static_cast<uint32_t>(kComponents.size());
    createInfo.componentTypes = kComponents.data();
    const XrResult result = xrCreateSpatialDiscoverySnapshotAsyncEXT_(context_.get(), &createInfo,
                                                                      &discoveryFuture_);
    if (XR_FAILED(result))
    {
        LOGE("xrCreateSpatialDiscoverySnapshotAsyncEXT failed: %d", result);
        discoveryFuture_ = XR_NULL_FUTURE_EXT;
    }
}

void PlaneTracker::CompleteDiscovery(XrSpace worldSpace, XrTime time)
{
    XrCreateSpatialDiscoverySnapshotCompletionInfoEXT completionInfo{
            XR_TYPE_CREATE_SPATIAL_DISCOVERY_SNAPSHOT_COMPLETION_INFO_EXT};
    completionInfo.baseSpace = worldSpace;
    completionInfo.time = time;
    completionInfo.future = discoveryFuture_;
    XrCreateSpatialDiscoverySnapshotCompletionEXT completion{
            XR_TYPE_CREATE_SPATIAL_DISCOVERY_SNAPSHOT_COMPLETION_EXT};
    const XrResult result = xrCreateSpatialDiscoverySnapshotCompleteEXT_(
            context_.get(), &completionInfo, &completion);
    discoveryFuture_ = XR_NULL_FUTURE_EXT;
    if (XR_FAILED(result) || XR_FAILED(completion.futureResult))
    {
        LOGE("Discovery snapshot failed: %d / %d", result, completion.futureResult);
        return;
    }
    XrSpatialSnapshotPtr snapshot(completion.snapshot,
                                  XrSpatialSnapshotDeleter{xrDestroySpatialSnapshotEXT_});
    ReadPlanes(snapshot.get());
}

void PlaneTracker::ReadPlanes(XrSpatialSnapshotEXT snapshot)
{
    XrSpatialComponentDataQueryConditionEXT condition{
            XR_TYPE_SPATIAL_COMPONENT_DATA_QUERY_CONDITION_EXT};
    condition.componentTypeCount = static_cast<uint32_t>(kComponents.size());
    condition.componentTypes = kComponents.data();

    // Two-call idiom: the entity count first, then the data.
    XrSpatialComponentDataQueryResultEXT queryResult{
            XR_TYPE_SPATIAL_COMPONENT_DATA_QUERY_RESULT_EXT};
    XrResult result = xrQuerySpatialComponentDataEXT_(snapshot, &condition, &queryResult);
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
        result = xrQuerySpatialComponentDataEXT_(snapshot, &condition, &queryResult);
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
        if (states[i] != XR_SPATIAL_ENTITY_TRACKING_STATE_TRACKING_EXT ||
            alignments[i] != XR_SPATIAL_PLANE_ALIGNMENT_HORIZONTAL_UPWARD_EXT)
        {
            continue;
        }
        // The rectangle spans two local axes of its center pose; the third is the normal. Take
        // the axis closest to up as the normal rather than assuming which one the runtime uses.
        const Mat4 pose = Mat4::FromPose(bounds[i].center);
        int normalAxis = 0;
        for (int axis = 1; axis < 3; ++axis)
        {
            if (std::fabs(Dot(pose.Axis(axis), up)) > std::fabs(Dot(pose.Axis(normalAxis), up)))
            {
                normalAxis = axis;
            }
        }
        XrVector3f normal = pose.Axis(normalAxis);
        if (Dot(normal, up) < 0.0f) normal = normal * -1.0f;
        if (Dot(normal, up) < kMinUpDot) continue;
        const int axisU = normalAxis == 0 ? 1 : 0;
        const int axisV = normalAxis == 2 ? 1 : 2;
        if (!loggedAxes_)
        {
            LOGI("Plane rectangles span local axes %d and %d; local axis %d is the normal", axisU,
                 axisV, normalAxis);
            loggedAxes_ = true;
        }
        Plane plane{};
        plane.center = pose.Position();
        plane.normal = normal;
        plane.axisU = pose.Axis(axisU);
        plane.axisV = pose.Axis(axisV);
        plane.halfU = bounds[i].extents.width * 0.5f;
        plane.halfV = bounds[i].extents.height * 0.5f;
        planes.push_back(plane);
    }
    if (planes.size() != planes_.size())
    {
        LOGI("Horizontal planes: %zu (of %u entities)", planes.size(), count);
    }
    planes_ = std::move(planes);
}

bool PlaneTracker::Raycast(const XrVector3f& origin, const XrVector3f& direction,
                           PlaneHit* hit) const
{
    bool found = false;
    for (const Plane& plane : planes_)
    {
        const float denominator = Dot(direction, plane.normal);
        if (std::fabs(denominator) < 1e-4f) continue;  // Parallel to the plane.
        const float t = Dot(plane.center - origin, plane.normal) / denominator;
        if (t <= 0.0f || (found && t >= hit->distance)) continue;
        const XrVector3f point = origin + direction * t;
        const XrVector3f local = point - plane.center;
        if (std::fabs(Dot(local, plane.axisU)) > plane.halfU ||
            std::fabs(Dot(local, plane.axisV)) > plane.halfV)
        {
            continue;
        }
        *hit = {point, plane.normal, t};
        found = true;
    }
    return found;
}

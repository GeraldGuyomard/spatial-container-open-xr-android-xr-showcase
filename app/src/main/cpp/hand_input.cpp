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

#include "hand_input.h"

#include "log.h"
#include "xr_math.h"

namespace
{

constexpr XrSpaceLocationFlags kPoseValid =
        XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;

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

bool HandInput::Initialize(XrInstance instance, XrSession session)
{
    if (!Load(instance, "xrCreateHandTrackerEXT", &xrCreateHandTrackerEXT_) ||
        !Load(instance, "xrDestroyHandTrackerEXT", &xrDestroyHandTrackerEXT_) ||
        !Load(instance, "xrLocateHandJointsEXT", &xrLocateHandJointsEXT_))
    {
        return false;
    }
    for (int index = 0; index < 2; ++index)
    {
        XrHandTrackerCreateInfoEXT createInfo{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        createInfo.hand = index == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
        createInfo.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        XrHandTrackerEXT tracker = XR_NULL_HANDLE;
        const XrResult result = xrCreateHandTrackerEXT_(session, &createInfo, &tracker);
        if (XR_FAILED(result))
        {
            // Typically XR_ERROR_PERMISSION_INSUFFICIENT without HAND_TRACKING.
            LOGE("xrCreateHandTrackerEXT failed: %d: pinch is off", result);
            return false;
        }
        trackers_[index] =
                XrHandTrackerPtr(tracker, XrHandTrackerDeleter{xrDestroyHandTrackerEXT_});
    }
    LOGI("Hand trackers created");
    return true;
}

void HandInput::Update(XrSpace worldSpace, XrTime time, const std::array<XrSpace, 2>& aimSpaces)
{
    for (int index = 0; index < 2; ++index)
    {
        HandState& hand = hands_[index];
        const bool wasPinching = hand.pinching;

        hand.aimValid = false;
        if (aimSpaces[index] != XR_NULL_HANDLE)
        {
            XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
            if (XR_SUCCEEDED(xrLocateSpace(aimSpaces[index], worldSpace, time, &location)) &&
                (location.locationFlags & kPoseValid) == kPoseValid)
            {
                // The aim pose points along its -Z axis.
                const Mat4 pose = Mat4::FromPose(location.pose);
                hand.rayOrigin = pose.Position();
                hand.rayDirection = Normalize(pose.Axis(2) * -1.0f);
                hand.aimValid = true;
            }
        }

        hand.jointsValid = false;
        if (trackers_[index] != nullptr)
        {
            std::array<XrHandJointLocationEXT, XR_HAND_JOINT_COUNT_EXT> joints{};
            XrHandJointLocationsEXT locations{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
            locations.jointCount = static_cast<uint32_t>(joints.size());
            locations.jointLocations = joints.data();
            XrHandJointsLocateInfoEXT locateInfo{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
            locateInfo.baseSpace = worldSpace;
            locateInfo.time = time;
            const XrHandJointLocationEXT& thumb = joints[XR_HAND_JOINT_THUMB_TIP_EXT];
            const XrHandJointLocationEXT& indexTip = joints[XR_HAND_JOINT_INDEX_TIP_EXT];
            if (XR_SUCCEEDED(
                        xrLocateHandJointsEXT_(trackers_[index].get(), &locateInfo, &locations)) &&
                locations.isActive == XR_TRUE &&
                (thumb.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
                (indexTip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0)
            {
                hand.thumbTip = thumb.pose.position;
                hand.indexTip = indexTip.pose.position;
                hand.jointsValid = true;
            }
        }

        if (hand.jointsValid)
        {
            const float distance = Length(hand.thumbTip - hand.indexTip);
            if (distance < kPinchClose) hand.pinching = true;
            if (distance > kPinchRelease) hand.pinching = false;
        }
        else
        {
            hand.pinching = false;  // Lost tracking opens the pinch.
        }
        hand.pinchStarted = hand.pinching && !wasPinching;
    }
}

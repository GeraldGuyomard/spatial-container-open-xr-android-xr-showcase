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

bool HandInput::initialize(XrInstance instance, XrSession session)
{
    if (!load(instance, "xrCreateHandTrackerEXT", &_xrCreateHandTrackerEXT) ||
        !load(instance, "xrDestroyHandTrackerEXT", &_xrDestroyHandTrackerEXT) ||
        !load(instance, "xrLocateHandJointsEXT", &_xrLocateHandJointsEXT))
    {
        return false;
    }
    for (int index = 0; index < 2; ++index)
    {
        XrHandTrackerCreateInfoEXT createInfo{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        createInfo.hand = index == 0 ? XR_HAND_LEFT_EXT : XR_HAND_RIGHT_EXT;
        createInfo.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        XrHandTrackerEXT tracker = XR_NULL_HANDLE;
        const XrResult result = _xrCreateHandTrackerEXT(session, &createInfo, &tracker);
        if (XR_FAILED(result))
        {
            // Typically XR_ERROR_PERMISSION_INSUFFICIENT without HAND_TRACKING.
            LOGE("xrCreateHandTrackerEXT failed: %d: pinch is off", result);
            return false;
        }
        _trackers[index] =
                XrHandTrackerPtr(tracker, XrHandTrackerDeleter{_xrDestroyHandTrackerEXT});
    }
    LOGI("Hand trackers created");
    return true;
}

void HandInput::update(XrSpace worldSpace, XrTime time, const std::array<XrSpace, 2>& aimSpaces)
{
    for (int index = 0; index < 2; ++index)
    {
        HandState& hand = _hands[index];
        const bool wasPinching = hand.pinching;

        hand.aimValid = false;
        if (aimSpaces[index] != XR_NULL_HANDLE)
        {
            XrSpaceLocation location{XR_TYPE_SPACE_LOCATION};
            if (XR_SUCCEEDED(xrLocateSpace(aimSpaces[index], worldSpace, time, &location)) &&
                (location.locationFlags & kPoseValid) == kPoseValid)
            {
                // The aim pose points along its -Z axis.
                const Mat4 pose = Mat4::fromPose(location.pose);
                hand.rayOrigin = pose.position();
                hand.rayDirection = normalize(pose.axis(2) * -1.0f);
                hand.aimValid = true;
            }
        }

        hand.jointsValid = false;
        hand.palmValid = false;
        if (_trackers[index] != nullptr)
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
                        _xrLocateHandJointsEXT(_trackers[index].get(), &locateInfo, &locations)) &&
                locations.isActive == XR_TRUE &&
                (thumb.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0 &&
                (indexTip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0)
            {
                hand.thumbTip = thumb.pose.position;
                hand.indexTip = indexTip.pose.position;
                // The joints sit inside the fingertips: subtract their radii to get the gap
                // between the skin surfaces.
                hand.pinchGap =
                        length(hand.thumbTip - hand.indexTip) - thumb.radius - indexTip.radius;
                hand.jointsValid = true;
            }
            const XrHandJointLocationEXT& palm = joints[XR_HAND_JOINT_PALM_EXT];
            if (locations.isActive == XR_TRUE && (palm.locationFlags & kPoseValid) == kPoseValid)
            {
                // A joint's +Y points out of the back of the hand.
                hand.palmCenter = palm.pose.position;
                hand.palmNormal = normalize(Mat4::fromPose(palm.pose).axis(1) * -1.0f);
                hand.palmValid = true;
            }
        }

        if (hand.jointsValid)
        {
            if (hand.pinchGap < kPinchClose) hand.pinching = true;
            if (hand.pinchGap > kPinchRelease) hand.pinching = false;
        }
        else
        {
            hand.pinching = false;  // Lost tracking opens the pinch.
        }
        hand.pinchStarted = hand.pinching && !wasPinching;
    }
}

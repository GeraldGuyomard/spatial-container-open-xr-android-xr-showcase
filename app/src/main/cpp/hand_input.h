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

// Hand input for both hands, in the app's world space:
// - the pointing ray, from the system aim pose (XR_EXT_hand_interaction's /input/aim/pose, through
//   an action space XrApp creates), so it matches the system pointer;
// - the pinch, from the gap between the thumb and index fingertips (XR_EXT_hand_tracking joints
//   and their radii), with hysteresis so it doesn't flicker.

#include <openxr/openxr.h>

#include <array>

#include "handle_ptr.h"

class HandState
{
public:
    bool aimValid = false;
    XrVector3f rayOrigin{};
    XrVector3f rayDirection{};  // Unit.
    bool jointsValid = false;
    XrVector3f thumbTip{};
    XrVector3f indexTip{};
    float pinchGap = 0.0f;  // Between the fingertip surfaces, in meters.
    bool palmValid = false;
    XrVector3f palmCenter{};
    XrVector3f palmNormal{};  // Unit, pointing out of the palm.
    bool pinching = false;
    bool pinchStarted = false;  // True on the frame the pinch closes.
};

class HandInput
{
public:
    HandInput() = default;
    HandInput(const HandInput&) = delete;
    HandInput& operator=(const HandInput&) = delete;

    // Creates the two hand trackers. Returns false (and logs why) if hand tracking is unavailable,
    // e.g. without the HAND_TRACKING permission. update() still locates the aim rays then, without
    // ever pinching.
    bool initialize(XrInstance instance, XrSession session);

    // Locates the joints and the aim spaces (0 = left, 1 = right; may be null) in `worldSpace`.
    // Call after xrSyncActions.
    void update(XrSpace worldSpace, XrTime time, const std::array<XrSpace, 2>& aimSpaces);

    const HandState& hand(int index) const { return _hands[index]; }

private:
    // Pinch closes below this gap between the thumb and index fingertip surfaces (the joints'
    // distance minus their radii) and opens again above the release one.
    static constexpr float kPinchClose = 0.008f;
    static constexpr float kPinchRelease = 0.025f;

    std::array<HandState, 2> _hands{};
    std::array<XrHandTrackerPtr, 2> _trackers;
    PFN_xrCreateHandTrackerEXT _xrCreateHandTrackerEXT = nullptr;
    PFN_xrDestroyHandTrackerEXT _xrDestroyHandTrackerEXT = nullptr;
    PFN_xrLocateHandJointsEXT _xrLocateHandJointsEXT = nullptr;
};

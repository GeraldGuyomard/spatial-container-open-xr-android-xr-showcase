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

#include <EGL/egl.h>
#include <jni.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>

#include <array>
#include <atomic>
#include <memory>
#include <vector>

#include "hand_input.h"
#include "handle_ptr.h"
#include "plane_tracker.h"
#include "renderer.h"

// Owns the OpenXR instance and session and one self-rendering, bounded Spatial Container. The
// container draws, around the user, the horizontal planes found in the room (PlaneTracker), a ray
// from each pointing hand with a marker where it hits a plane (HandInput), and a rotating cube in
// a wireframe box wherever the user pinches on a plane.
//
// Planes, hands and cubes all live in a fixed world space (a LOCAL reference space). The
// container's own space follows the container, which the user can move with its system handle, so
// each frame the world is located in the container's space and drawn through that transform: the
// content stays put in the room whatever happens to the container.
class XrApp
{
public:
    XrApp(JavaVM* vm, jobject activity) : vm_(vm), activity_(activity) {}
    ~XrApp();
    XrApp(const XrApp&) = delete;
    XrApp& operator=(const XrApp&) = delete;

    bool Initialize();
    // Processes OpenXR events. Sets *exitRequested when the app should quit.
    void PollEvents(bool* exitRequested);
    bool IsSessionRunning() const { return sessionRunning_; }
    void RenderFrame();

    // Thread-safe: called from the UI thread.
    void RequestClear() { clearRequested_ = true; }
    int PlaneCount() const { return planeCount_; }
    int PlacedCount() const { return placedCount_; }

private:
    // What the container submits in xrEndFrame; must stay alive until that call.
    class ContainerSubmission
    {
    public:
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrSpatialContainerCompositionLayerViewConfigurationEXT viewConfig{
                XR_TYPE_SPATIAL_CONTAINER_COMPOSITION_LAYER_VIEW_CONFIGURATION_EXT};
        std::array<XrCompositionLayerProjectionView, 2> views{
                XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                XrCompositionLayerProjectionView{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        const XrCompositionLayerBaseHeader* layer = nullptr;
        XrSpatialContainerLayerVolumeClippingEXT clipping{
                XR_TYPE_SPATIAL_CONTAINER_LAYER_VOLUME_CLIPPING_EXT};
    };

    bool CreateInstance();
    bool InitializeSystem();
    bool CreateSession();
    void CreateActions();
    bool CreateWorldSpace();
    bool CreateContainer();
    void DestroyContainer();
    void HandleContainerEvent(const XrEventDataBuffer& event);
    void SyncActions();
    // Hover hits, pinch placements and the panel's Clear request.
    void UpdateInteraction(XrTime time);
    void UpdateRenderingState();
    SceneInput BuildSceneInput(float timeSeconds) const;
    // Renders the container; returns true and fills `submission` if it has a layer this frame.
    bool RenderContainer(XrTime displayTime, ContainerSubmission* submission);
    float Seconds(XrTime time) const;

    // A cube placed with a pinch, in world space.
    class PlacedCube
    {
    public:
        XrVector3f base{};
        XrTime placedAt = 0;
    };
    static constexpr size_t kMaxPlaced = 32;

    JavaVM* vm_ = nullptr;
    jobject activity_ = nullptr;  // Global ref owned by the caller.
    std::atomic<bool> clearRequested_{false};
    std::atomic<int> planeCount_{0};
    std::atomic<int> placedCount_{0};

    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    XrSessionState sessionState_ = XR_SESSION_STATE_UNKNOWN;
    bool sessionRunning_ = false;
    XrEnvironmentBlendMode blendMode_ = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    XrViewConfigurationType viewConfigType_ = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    std::vector<XrViewConfigurationView> configViews_;
    bool hasHandInteraction_ = false;
    bool hasHandTracking_ = false;
    bool hasPlaneTracking_ = false;
    XrTime startTime_ = 0;

    // Container state, from the runtime's events.
    bool visible_ = false;
    bool interactable_ = false;
    bool rendering_ = false;
    bool closed_ = false;
    bool lastCanSubmit_ = false;
    bool worldLocated_ = true;
    XrSpatialContainerBoundsModeEXT boundsMode_ = XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT;

    // Interaction state, in world space.
    std::vector<PlacedCube> placed_;
    std::array<PlaneHit, 2> hits_{};
    std::array<bool, 2> hitValid_{};

    // Actions belong to actionSet_ and are destroyed with it.
    XrAction aimAction_ = XR_NULL_HANDLE;
    std::array<XrPath, 2> handPaths_{XR_NULL_PATH, XR_NULL_PATH};

    // Owned objects. Members are destroyed in reverse declaration order, so the order below is
    // the teardown order read bottom-up: the container (its render target, space and handle), the
    // hand trackers, the plane tracker, the world and aim spaces and action set, the session, the
    // GPU device (after the session that used it), the instance, and last the thread's JNI
    // attachment (global refs are deleted through it until then).
    AttachedJniEnvPtr env_;
    XrInstancePtr instance_;
    std::unique_ptr<Renderer> renderer_;
    XrSessionPtr session_;
    XrActionSetPtr actionSet_;
    std::array<XrSpacePtr, 2> aimSpaces_;
    XrSpacePtr worldSpace_;
    std::unique_ptr<PlaneTracker> planeTracker_;
    std::unique_ptr<HandInput> handInput_;
    XrSpatialContainerPtr container_;
    XrSpacePtr containerSpace_;
    std::unique_ptr<RenderTarget> target_;

    PFN_xrCreateSpatialContainerEXT xrCreateSpatialContainerEXT_ = nullptr;
    PFN_xrDestroySpatialContainerEXT xrDestroySpatialContainerEXT_ = nullptr;
    PFN_xrCreateSpatialContainerSpaceEXT xrCreateSpatialContainerSpaceEXT_ = nullptr;
    PFN_xrRequestSpatialContainerVisibleEXT xrRequestSpatialContainerVisibleEXT_ = nullptr;
    PFN_xrRequestSpatialContainerBoundsModeEXT xrRequestSpatialContainerBoundsModeEXT_ = nullptr;
    PFN_xrGetSpatialContainerBoundsEXT xrGetSpatialContainerBoundsEXT_ = nullptr;
    PFN_xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT
            xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT_ = nullptr;
    PFN_xrBeginSpatialContainerRenderingEXT xrBeginSpatialContainerRenderingEXT_ = nullptr;
    PFN_xrEndSpatialContainerRenderingEXT xrEndSpatialContainerRenderingEXT_ = nullptr;
    PFN_xrLocateSpatialContainerViewsEXT xrLocateSpatialContainerViewsEXT_ = nullptr;
};

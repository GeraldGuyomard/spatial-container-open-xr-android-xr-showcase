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

#include <atomic>
#include <memory>
#include <vector>

#include "handle_ptr.h"
#include "renderer.h"

// Owns the OpenXR instance/session and several self-rendering Spatial Containers showing the same
// scene. Each container has its own state and render target; everything else is shared.
class XrApp {
public:
    // Number of containers created at start (identical content, different accent colours).
    static constexpr int kContainerCount = 2;

    XrApp(JavaVM* vm, jobject activity) : vm_(vm), activity_(activity) {}
    ~XrApp();
    XrApp(const XrApp&) = delete;
    XrApp& operator=(const XrApp&) = delete;

    bool Initialize();
    // Processes OpenXR events. Sets *exitRequested when the app should quit.
    void PollEvents(bool* exitRequested);
    bool IsSessionRunning() const { return sessionRunning_; }
    // Thread-safe: called from the UI thread. Acts on the first container.
    void RequestToggle() { toggleRequested_ = true; }
    bool IsImmersive() const { return immersive_; }
    void RenderFrame();

private:
    // One spatial container and its per-container state. Members are destroyed in reverse order:
    // the render target (swapchain), the container's space, then the container.
    struct Container {
        int id = 0;  // 1-based, used in logs.
        float accent[3] = {1.0f, 1.0f, 1.0f};
        XrSpatialContainerPtr handle;
        XrSpacePtr space;
        std::unique_ptr<RenderTarget> target;
        bool visible = false;
        bool interactable = false;
        bool rendering = false;
        bool closed = false;
        bool lastCanSubmit = false;
        bool toggleHovered = false;
        XrSpatialContainerBoundsModeEXT boundsMode = XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT;
        XrExtent3Df bounds = {0.6f, 0.6f, 0.6f};
        bool infiniteBounds = false;

        bool Immersive() const {
            return boundsMode == XR_SPATIAL_CONTAINER_BOUNDS_MODE_IMMERSIVE_EXT;
        }
    };

    // What one container submits in xrEndFrame; must stay alive until that call.
    struct ContainerSubmission {
        XrCompositionLayerProjection projection{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrSpatialContainerCompositionLayerViewConfigurationEXT viewConfig{
                XR_TYPE_SPATIAL_CONTAINER_COMPOSITION_LAYER_VIEW_CONFIGURATION_EXT};
        XrCompositionLayerProjectionView views[2] = {{XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW},
                                                     {XR_TYPE_COMPOSITION_LAYER_PROJECTION_VIEW}};
        const XrCompositionLayerBaseHeader* layer = nullptr;
        XrSpatialContainerLayerVolumeClippingEXT clipping{
                XR_TYPE_SPATIAL_CONTAINER_LAYER_VOLUME_CLIPPING_EXT};
    };

    bool CreateInstance();
    bool InitializeSystem();
    bool CreateSession();
    void CreateActions();
    bool CreateContainer(Container& container);
    void DestroyContainer(Container& container);
    Container* FindContainer(XrSpatialContainerEXT handle);
    void HandleContainerEvent(const XrEventDataBuffer& event);
    void PollActions(XrTime now);
    XrVector3f ToggleCubeCenter(const Container& container) const;
    bool AimHitsToggleCube(const Container& container, const XrPosef& aim) const;
    void RequestBoundsMode(Container& container, XrSpatialContainerBoundsModeEXT mode);
    void ToggleBoundsMode(Container& container);
    void UpdateRenderingState(Container& container);
    // Renders one container; returns true and fills `submission` if it has a layer this frame.
    bool RenderContainer(Container& container, XrTime displayTime, ContainerSubmission* submission);

    // Half extent of the toggle cube, in meters.
    static constexpr float kToggleCubeHalf = 0.04f;

    JavaVM* vm_;
    jobject activity_;  // Global ref owned by the caller.
    std::atomic<bool> toggleRequested_{false};
    std::atomic<bool> immersive_{false};  // Mirrors the first container, for the UI.

    XrSystemId systemId_ = XR_NULL_SYSTEM_ID;
    XrSessionState sessionState_ = XR_SESSION_STATE_UNKNOWN;
    bool sessionRunning_ = false;
    XrEnvironmentBlendMode blendMode_ = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    XrViewConfigurationType viewConfigType_ = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    std::vector<XrViewConfigurationView> configViews_;
    bool hasHandInteraction_ = false;
    // Initial bounds mode of new containers (immersive if the system has no bounded mode).
    XrSpatialContainerBoundsModeEXT initialBoundsMode_ = XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT;

    // Actions belong to actionSet_ and are destroyed with it.
    XrAction selectAction_ = XR_NULL_HANDLE;
    XrAction aimAction_ = XR_NULL_HANDLE;
    XrPath handPaths_[2] = {XR_NULL_PATH, XR_NULL_PATH};

    // Owned objects. Members are destroyed in reverse declaration order, so the order below is
    // the teardown order read bottom-up: containers (and their swapchains), the aim spaces and
    // action set, the session, the GPU device (after the session that used it), the instance,
    // and last the thread's JNI attachment (global refs are deleted through it until then).
    AttachedJniEnvPtr env_;
    XrInstancePtr instance_;
    std::unique_ptr<Renderer> renderer_;
    XrSessionPtr session_;
    XrActionSetPtr actionSet_;
    XrSpacePtr aimSpaces_[2];
    std::vector<std::unique_ptr<Container>> containers_;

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

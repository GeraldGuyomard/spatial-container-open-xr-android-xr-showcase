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
#include <mutex>
#include <vector>

#include "hand_input.h"
#include "handle_ptr.h"
#include "plane_tracker.h"
#include "renderer.h"
#include "scene_mesh.h"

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
    XrApp(JavaVM* vm, jobject activity) : _vm(vm), _activity(activity) {}
    ~XrApp();
    XrApp(const XrApp&) = delete;
    XrApp& operator=(const XrApp&) = delete;

    bool initialize();
    // Processes OpenXR events. Sets *exitRequested when the app should quit.
    void pollEvents(bool* exitRequested);
    bool isSessionRunning() const { return _sessionRunning; }
    void renderFrame();

    // Thread-safe: called from the UI thread.
    void requestClear() { _clearRequested = true; }
    void requestImmersive() { _immersiveRequested = true; }
    void setMeshVisible(bool visible) { _meshVisible = visible; }
    SceneMeshStats meshStats() const
    {
        std::lock_guard<std::mutex> lock(_meshStatsMutex);
        return _meshStats;
    }
    bool hasMesh() const { return _meshAvailable; }
    int horizontalPlaneCount() const { return _horizontalPlaneCount; }
    int verticalPlaneCount() const { return _verticalPlaneCount; }
    int placedCount() const { return _placedCount; }
    // The width the container is created with, in meters, before the runtime adjusts it.
    static float suggestedContainerWidth();
    // Whether the runtime currently lets the container receive input; safe from any thread.
    bool isInteractable() const { return _interactable; }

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

    bool _createInstance();
    bool _initializeSystem();
    bool _createSession();
    void _createActions();
    bool _createWorldSpace();
    void _requestBoundsMode(XrSpatialContainerBoundsModeEXT mode);
    // Places the exit button above the left palm while immersive, and checks the right hand's ray
    // against it. Returns true if the right hand pinched it this frame.
    // Whether our ray and pinch act: while the container is interactable, and always in immersive
    // mode, where the palm exit button is the only way out.
    bool _inputActive() const;
    bool _updateExitButton(XrTime time);
    bool _createContainer();
    void _destroyContainer();
    void _handleContainerEvent(const XrEventDataBuffer& event);
    void _syncActions();
    // Hover hits, pinch placements and the panel's Clear request.
    void _updateInteraction(XrTime time);
    void _updateRenderingState();
    SceneInput _buildSceneInput(float timeSeconds) const;
    // Renders the container; returns true and fills `submission` if it has a layer this frame.
    bool _renderContainer(XrTime displayTime, ContainerSubmission* submission);
    float _seconds(XrTime time) const;

    // A cube placed with a pinch, in world space.
    class PlacedCube
    {
    public:
        XrVector3f base{};
        XrTime placedAt = 0;
    };
    static constexpr size_t kMaxPlaced = 32;

    // The exit button, in world space: a square facing the head.
    class ExitButton
    {
    public:
        bool visible = false;
        bool hovered = false;
        XrVector3f center{};
        XrVector3f normal{};  // Toward the head.
        XrVector3f right{};
        XrVector3f up{};
        float distance = 0.0f;  // Along the right hand's ray, when hovered.
        XrVector3f hitPoint{};
    };

    JavaVM* _vm = nullptr;
    jobject _activity = nullptr;  // Global ref owned by the caller.
    std::atomic<bool> _clearRequested{false};
    std::atomic<bool> _immersiveRequested{false};
    std::atomic<bool> _meshVisible{true};
    std::atomic<bool> _meshAvailable{false};
    mutable std::mutex _meshStatsMutex;
    SceneMeshStats _meshStats{};  // A copy for the UI thread, under _meshStatsMutex.
    std::atomic<int> _horizontalPlaneCount{0};
    std::atomic<int> _verticalPlaneCount{0};
    std::atomic<int> _placedCount{0};

    XrSystemId _systemId = XR_NULL_SYSTEM_ID;
    XrSessionState _sessionState = XR_SESSION_STATE_UNKNOWN;
    bool _sessionRunning = false;
    XrEnvironmentBlendMode _blendMode = XR_ENVIRONMENT_BLEND_MODE_OPAQUE;
    XrViewConfigurationType _viewConfigType = XR_VIEW_CONFIGURATION_TYPE_PRIMARY_STEREO;
    std::vector<XrViewConfigurationView> _configViews;
    bool _hasHandInteraction = false;
    bool _hasHandTracking = false;
    bool _hasPlaneTracking = false;
    bool _hasPlaneSubsumedBy = false;  // XR_ANDROID_spatial_component_subsumed_by.
    bool _hasSceneMeshing = false;
    bool _loggedMeshHandoff = false;
    XrTime _startTime = 0;

    // Container state, from the runtime's events.
    bool _visible = false;
    // Set by the runtime only (XR_EXT_spatial_container): read by the UI thread too.
    std::atomic<bool> _interactable{false};
    // A hand's pinch counts only once the hand has been seen open while input is active, so the
    // pinch that gives focus back to the container doesn't also place a cube.
    std::array<bool, 2> _pinchArmed{};
    bool _loggedIgnoredPinch = false;    // One log per period without input.
    std::array<bool, 2> _wasPinching{};  // For the pinch trace: logs each close and open.
    bool _rendering = false;
    bool _closed = false;
    bool _lastCanSubmit = false;
    bool _worldLocated = true;
    XrSpatialContainerBoundsModeEXT _boundsMode = XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT;

    // Interaction state, in world space.
    std::vector<PlacedCube> _placed;
    std::array<PlaneHit, 2> _hits{};
    std::array<bool, 2> _hitValid{};
    ExitButton _exitButton{};

    // Actions belong to _actionSet and are destroyed with it.
    XrAction _aimAction = XR_NULL_HANDLE;
    std::array<XrPath, 2> _handPaths{XR_NULL_PATH, XR_NULL_PATH};

    // Owned objects. Members are destroyed in reverse declaration order, so the order below is
    // the teardown order read bottom-up: the container (its render target, space and handle), the
    // hand trackers, the scene mesh tracker, the plane tracker, the world and aim spaces and action
    // set, the session, the GPU device (after the session that used it), the instance, and last the
    // thread's JNI attachment (global refs are deleted through it until then).
    AttachedJniEnvPtr _env;
    XrInstancePtr _instance;
    std::unique_ptr<Renderer> _renderer;
    XrSessionPtr _session;
    XrActionSetPtr _actionSet;
    std::array<XrSpacePtr, 2> _aimSpaces;
    XrSpacePtr _worldSpace;
    XrSpacePtr _viewSpace;  // The head, to turn the exit button toward it.
    std::unique_ptr<PlaneTracker> _planeTracker;
    std::unique_ptr<SceneMeshTracker> _sceneMesh;
    // The wireframe drawn this frame, kept alive while the frame uses it.
    std::shared_ptr<const SceneMeshData> _meshData;
    std::unique_ptr<HandInput> _handInput;
    XrSpatialContainerPtr _container;
    XrSpacePtr _containerSpace;
    std::unique_ptr<RenderTarget> _target;

    PFN_xrCreateSpatialContainerEXT _xrCreateSpatialContainerEXT = nullptr;
    PFN_xrDestroySpatialContainerEXT _xrDestroySpatialContainerEXT = nullptr;
    PFN_xrCreateSpatialContainerSpaceEXT _xrCreateSpatialContainerSpaceEXT = nullptr;
    PFN_xrRequestSpatialContainerVisibleEXT _xrRequestSpatialContainerVisibleEXT = nullptr;
    PFN_xrRequestSpatialContainerBoundsModeEXT _xrRequestSpatialContainerBoundsModeEXT = nullptr;
    PFN_xrGetSpatialContainerBoundsEXT _xrGetSpatialContainerBoundsEXT = nullptr;
    PFN_xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT
            _xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT = nullptr;
    PFN_xrBeginSpatialContainerRenderingEXT _xrBeginSpatialContainerRenderingEXT = nullptr;
    PFN_xrEndSpatialContainerRenderingEXT _xrEndSpatialContainerRenderingEXT = nullptr;
    PFN_xrLocateSpatialContainerViewsEXT _xrLocateSpatialContainerViewsEXT = nullptr;
};

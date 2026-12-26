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

#include "xr_app.h"

#include "log.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#define XR_CHECK(call)                                                             \
    do                                                                             \
    {                                                                              \
        XrResult checkResult = (call);                                             \
        if (XR_FAILED(checkResult))                                                \
        {                                                                          \
            LOGE("%s failed: %d (%s:%d)", #call, checkResult, __FILE__, __LINE__); \
            return false;                                                          \
        }                                                                          \
    } while (false)

namespace
{

// A 1 m box: small enough for the Compose panel to start just outside it, and for its white base
// (which starts moving the container when pinched) to stay out of the way. Content is drawn beyond
// the box anyway, since the layer turns volume clipping off.
constexpr XrExtent3Df kSuggestedBounds = {1.0f, 1.0f, 1.0f};
// Length of the ray when it hits nothing.
constexpr float kRayLength = 2.0f;
// The exit button: its half size, how far it floats off the left palm, and how directly the palm
// must face the head (cosine) for it to show.
constexpr float kExitHalf = 0.035f;
constexpr float kExitOffset = 0.07f;
constexpr float kExitMinFacing = 0.5f;

template <typename T>
bool loadFunction(XrInstance instance, const char* name, T* function)
{
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name,
                                        reinterpret_cast<PFN_xrVoidFunction*>(function))))
    {
        LOGE("Missing OpenXR function %s", name);
        return false;
    }
    return true;
}

bool hasExtension(const std::vector<XrExtensionProperties>& extensions, std::string_view name)
{
    return std::any_of(extensions.begin(), extensions.end(),
                       [name](const auto& extension)
                       {
                           return name == extension.extensionName;
                       });
}

// Copies `text` into a fixed-size name field of an OpenXR struct, truncated and null-terminated.
void copyName(std::span<char> field, std::string_view text)
{
    const size_t copied = text.copy(field.data(), field.size() - 1);
    field[copied] = '\0';
}

const char* handName(int hand)
{
    return hand == 0 ? "left" : "right";
}

}  // namespace

float XrApp::suggestedContainerWidth()
{
    return kSuggestedBounds.width;
}

XrApp::~XrApp()
{
    // Ends rendering of the container if it is still open. Everything else is released by the
    // members' destructors, in the order documented in xr_app.h.
    _destroyContainer();
}

bool XrApp::initialize()
{
    JNIEnv* env = nullptr;
    if (_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
    _env = AttachedJniEnvPtr(env, JniDetachDeleter{_vm});

    _renderer = std::make_unique<Renderer>(_vm);
    if (!_createInstance() || !_initializeSystem() ||
        !_renderer->initialize(_instance.get(), _systemId) || !_createSession() ||
        !_createWorldSpace())
    {
        return false;
    }

    // Planes and hands are optional: without them (no extension, permission denied) the app
    // still runs and says so in the log.
    if (_hasPlaneTracking)
    {
        _planeTracker = std::make_unique<PlaneTracker>();
        if (!_planeTracker->initialize(_instance.get(), _systemId, _session.get(),
                                       _hasPlaneSubsumedBy))
        {
            _planeTracker.reset();
        }
    }
    else
    {
        LOGE("Plane tracking extensions are missing: planes are off");
    }
    if (_hasSceneMeshing)
    {
        _sceneMesh = std::make_unique<SceneMeshTracker>();
        if (!_sceneMesh->initialize(_instance.get(), _systemId, _session.get()))
        {
            _sceneMesh.reset();
        }
    }
    else
    {
        LOGE("%s is missing: the mesh is off", XR_ANDROID_SCENE_MESHING_EXTENSION_NAME);
    }
    _meshAvailable = _sceneMesh != nullptr;
    // The aim rays don't need hand tracking: only the pinch does.
    _handInput = std::make_unique<HandInput>();
    if (!_hasHandTracking)
    {
        LOGE("%s is missing: pinch is off", XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    }
    else
    {
        _handInput->initialize(_instance.get(), _session.get());
    }

    _target = _renderer->createTarget();
    return _createContainer();
}

bool XrApp::_createInstance()
{
    PFN_xrInitializeLoaderKHR initializeLoader = nullptr;
    if (!loadFunction(XR_NULL_HANDLE, "xrInitializeLoaderKHR", &initializeLoader)) return false;
    XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    loaderInfo.applicationVM = _vm;
    loaderInfo.applicationContext = _activity;
    XR_CHECK(initializeLoader(reinterpret_cast<const XrLoaderInitInfoBaseHeaderKHR*>(&loaderInfo)));

    uint32_t count = 0;
    XR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, 0, &count, nullptr));
    std::vector<XrExtensionProperties> available(count, {XR_TYPE_EXTENSION_PROPERTIES});
    XR_CHECK(xrEnumerateInstanceExtensionProperties(nullptr, count, &count, available.data()));
    LOGI("Runtime offers %u OpenXR instance extensions:", count);
    for (const auto& extension : available)
        LOGI("  %s v%u", extension.extensionName, extension.extensionVersion);

    std::vector<const char*> extensions = {
            XR_KHR_ANDROID_CREATE_INSTANCE_EXTENSION_NAME,
            XR_EXT_SPATIAL_CONTAINER_EXTENSION_NAME,
            XR_EXT_SPATIAL_CONTAINER_SELF_RENDERING_EXTENSION_NAME,
            // The renderer: Dawn presents to an Android Surface, and a GL ES binding creates the
            // session.
            XR_KHR_ANDROID_SURFACE_SWAPCHAIN_EXTENSION_NAME,
            XR_KHR_OPENGL_ES_ENABLE_EXTENSION_NAME,
    };
    for (const char* name : extensions)
    {
        if (!hasExtension(available, name))
        {
            LOGE("Required extension %s is not supported", name);
            return false;
        }
    }
    _hasHandInteraction = hasExtension(available, XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    if (_hasHandInteraction) extensions.push_back(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    _hasHandTracking = hasExtension(available, XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    if (_hasHandTracking) extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    _hasPlaneTracking =
            std::all_of(kPlaneTrackingExtensions.begin(), kPlaneTrackingExtensions.end(),
                        [&](const char* name)
                        {
                            return hasExtension(available, name);
                        });
    _hasSceneMeshing = hasExtension(available, XR_ANDROID_SCENE_MESHING_EXTENSION_NAME);
    if (_hasSceneMeshing) extensions.push_back(XR_ANDROID_SCENE_MESHING_EXTENSION_NAME);
    if (_hasPlaneTracking)
    {
        for (const char* name : kPlaneTrackingExtensions) extensions.push_back(name);
        _hasPlaneSubsumedBy =
                hasExtension(available, XR_ANDROID_SPATIAL_COMPONENT_SUBSUMED_BY_EXTENSION_NAME);
        if (_hasPlaneSubsumedBy)
        {
            extensions.push_back(XR_ANDROID_SPATIAL_COMPONENT_SUBSUMED_BY_EXTENSION_NAME);
        }
    }

    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = _vm;
    androidInfo.applicationActivity = _activity;

    XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    createInfo.next = &androidInfo;
    copyName(createInfo.applicationInfo.applicationName, "SpatialContainerDemo");
    createInfo.applicationInfo.applicationVersion = 1;
    copyName(createInfo.applicationInfo.engineName, "Dawn");
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_1;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    createInfo.enabledExtensionNames = extensions.data();
    XrInstance instance = XR_NULL_HANDLE;
    XR_CHECK(xrCreateInstance(&createInfo, &instance));
    _instance = XrInstancePtr(instance);

    return loadFunction(_instance.get(), "xrCreateSpatialContainerEXT",
                        &_xrCreateSpatialContainerEXT) &&
           loadFunction(_instance.get(), "xrDestroySpatialContainerEXT",
                        &_xrDestroySpatialContainerEXT) &&
           loadFunction(_instance.get(), "xrCreateSpatialContainerSpaceEXT",
                        &_xrCreateSpatialContainerSpaceEXT) &&
           loadFunction(_instance.get(), "xrRequestSpatialContainerVisibleEXT",
                        &_xrRequestSpatialContainerVisibleEXT) &&
           loadFunction(_instance.get(), "xrRequestSpatialContainerBoundsModeEXT",
                        &_xrRequestSpatialContainerBoundsModeEXT) &&
           loadFunction(_instance.get(), "xrGetSpatialContainerBoundsEXT",
                        &_xrGetSpatialContainerBoundsEXT) &&
           loadFunction(_instance.get(),
                        "xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT",
                        &_xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT) &&
           loadFunction(_instance.get(), "xrBeginSpatialContainerRenderingEXT",
                        &_xrBeginSpatialContainerRenderingEXT) &&
           loadFunction(_instance.get(), "xrEndSpatialContainerRenderingEXT",
                        &_xrEndSpatialContainerRenderingEXT) &&
           loadFunction(_instance.get(), "xrLocateSpatialContainerViewsEXT",
                        &_xrLocateSpatialContainerViewsEXT);
}

bool XrApp::_initializeSystem()
{
    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(_instance.get(), &systemInfo, &_systemId));

    XrSystemSpatialContainerPropertiesEXT containerProperties{
            XR_TYPE_SYSTEM_SPATIAL_CONTAINER_PROPERTIES_EXT};
    XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
    systemProperties.next = &containerProperties;
    XR_CHECK(xrGetSystemProperties(_instance.get(), _systemId, &systemProperties));
    LOGI("System %s: max containers %u, bounded %d, immersive %d", systemProperties.systemName,
         containerProperties.maxSpatialContainerCount, containerProperties.supportsBounded,
         containerProperties.supportsImmersive);
    if (containerProperties.supportsBounded == XR_FALSE)
    {
        // Immersive mode would hide the Compose panel, so it isn't a fallback.
        LOGE("Bounded spatial containers are not supported");
        return false;
    }

    uint32_t count = 0;
    XR_CHECK(_xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT(
            _instance.get(), _systemId, 0, &count, nullptr));
    std::vector<XrSpatialContainerGraphicsPresentationEXT> presentations(count);
    XR_CHECK(_xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT(
            _instance.get(), _systemId, count, &count, presentations.data()));
    if (std::find(presentations.begin(), presentations.end(),
                  XR_SPATIAL_CONTAINER_GRAPHICS_PRESENTATION_SELF_RENDERING_EXT) ==
        presentations.end())
    {
        LOGE("Self-rendering spatial containers are not supported");
        return false;
    }

    XR_CHECK(xrEnumerateViewConfigurationViews(_instance.get(), _systemId, _viewConfigType, 0,
                                               &count, nullptr));
    _configViews.assign(count, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    XR_CHECK(xrEnumerateViewConfigurationViews(_instance.get(), _systemId, _viewConfigType, count,
                                               &count, _configViews.data()));
    if (_configViews.size() != 2)
    {
        LOGE("Expected a stereo view configuration, got %zu views", _configViews.size());
        return false;
    }

    XR_CHECK(xrEnumerateEnvironmentBlendModes(_instance.get(), _systemId, _viewConfigType, 0,
                                              &count, nullptr));
    std::vector<XrEnvironmentBlendMode> blendModes(count);
    XR_CHECK(xrEnumerateEnvironmentBlendModes(_instance.get(), _systemId, _viewConfigType, count,
                                              &count, blendModes.data()));
    // Prefer modes that keep the real world visible around the container.
    for (XrEnvironmentBlendMode preferred :
         {XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND, XR_ENVIRONMENT_BLEND_MODE_ADDITIVE,
          XR_ENVIRONMENT_BLEND_MODE_OPAQUE})
    {
        if (std::find(blendModes.begin(), blendModes.end(), preferred) != blendModes.end())
        {
            _blendMode = preferred;
            break;
        }
    }
    LOGI("Environment blend mode: %d", _blendMode);
    return true;
}

bool XrApp::_createSession()
{
    XrSessionCreateInfoSpatialContainersEXT containersInfo{
            XR_TYPE_SESSION_CREATE_INFO_SPATIAL_CONTAINERS_EXT};
    containersInfo.next = _renderer->sessionBinding();
    XrSessionCreateInfo createInfo{XR_TYPE_SESSION_CREATE_INFO};
    createInfo.next = &containersInfo;
    createInfo.systemId = _systemId;
    XrSession session = XR_NULL_HANDLE;
    XR_CHECK(xrCreateSession(_instance.get(), &createInfo, &session));
    _session = XrSessionPtr(session);

    _createActions();
    return true;
}

void XrApp::_createActions()
{
    XrActionSetCreateInfo actionSetInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
    copyName(actionSetInfo.actionSetName, "pointing");
    copyName(actionSetInfo.localizedActionSetName, "Pointing");
    XrActionSet actionSet = XR_NULL_HANDLE;
    if (XR_FAILED(xrCreateActionSet(_instance.get(), &actionSetInfo, &actionSet))) return;
    _actionSet = XrActionSetPtr(actionSet);

    xrStringToPath(_instance.get(), "/user/hand/left", &_handPaths[0]);
    xrStringToPath(_instance.get(), "/user/hand/right", &_handPaths[1]);

    XrActionCreateInfo actionInfo{XR_TYPE_ACTION_CREATE_INFO};
    actionInfo.countSubactionPaths = static_cast<uint32_t>(_handPaths.size());
    actionInfo.subactionPaths = _handPaths.data();
    actionInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
    copyName(actionInfo.actionName, "aim");
    copyName(actionInfo.localizedActionName, "Aim");
    if (XR_FAILED(xrCreateAction(_actionSet.get(), &actionInfo, &_aimAction))) return;

    // Only the aim pose is bound: the pinch comes from the hand joints (HandInput).
    auto suggest = [this](const char* profile)
    {
        XrPath profilePath;
        xrStringToPath(_instance.get(), profile, &profilePath);
        std::vector<XrActionSuggestedBinding> bindings;
        for (const char* hand : {"left", "right"})
        {
            XrPath aim;
            xrStringToPath(_instance.get(),
                           (std::string("/user/hand/") + hand + "/input/aim/pose").c_str(), &aim);
            bindings.push_back({_aimAction, aim});
        }
        XrInteractionProfileSuggestedBinding suggested{
                XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggested.interactionProfile = profilePath;
        suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
        suggested.suggestedBindings = bindings.data();
        if (XR_FAILED(xrSuggestInteractionProfileBindings(_instance.get(), &suggested)))
        {
            LOGE("Bindings rejected for %s", profile);
        }
    };
    suggest("/interaction_profiles/khr/simple_controller");
    if (_hasHandInteraction) suggest("/interaction_profiles/ext/hand_interaction_ext");

    for (int hand = 0; hand < 2; ++hand)
    {
        XrActionSpaceCreateInfo spaceInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        spaceInfo.action = _aimAction;
        spaceInfo.subactionPath = _handPaths[hand];
        spaceInfo.poseInActionSpace.orientation.w = 1.0f;
        XrSpace space = XR_NULL_HANDLE;
        if (XR_SUCCEEDED(xrCreateActionSpace(_session.get(), &spaceInfo, &space)))
        {
            _aimSpaces[hand] = XrSpacePtr(space);
        }
    }

    const std::array<XrActionSet, 1> actionSets{_actionSet.get()};
    XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attachInfo.countActionSets = static_cast<uint32_t>(actionSets.size());
    attachInfo.actionSets = actionSets.data();
    xrAttachSessionActionSets(_session.get(), &attachInfo);
}

bool XrApp::_createWorldSpace()
{
    // LOCAL: fixed in the room and gravity-aligned (+Y up), unlike the container's space.
    XrReferenceSpaceCreateInfo createInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    createInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    createInfo.poseInReferenceSpace.orientation.w = 1.0f;
    XrSpace space = XR_NULL_HANDLE;
    XR_CHECK(xrCreateReferenceSpace(_session.get(), &createInfo, &space));
    _worldSpace = XrSpacePtr(space);

    createInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    space = XR_NULL_HANDLE;
    XR_CHECK(xrCreateReferenceSpace(_session.get(), &createInfo, &space));
    _viewSpace = XrSpacePtr(space);
    return true;
}

void XrApp::_requestBoundsMode(XrSpatialContainerBoundsModeEXT mode)
{
    if (_container == nullptr) return;
    LOGI("Requesting %s mode",
         mode == XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT ? "bounded" : "immersive");
    XrSpatialContainerBoundsModeRequestInfoEXT modeInfo{
            XR_TYPE_SPATIAL_CONTAINER_BOUNDS_MODE_REQUEST_INFO_EXT};
    modeInfo.boundsMode = mode;
    const XrResult result = _xrRequestSpatialContainerBoundsModeEXT(_container.get(), &modeInfo);
    if (XR_FAILED(result)) LOGE("xrRequestSpatialContainerBoundsModeEXT failed: %d", result);
}

bool XrApp::_createContainer()
{
    XrSpatialContainerCreateInfoEXT createInfo{XR_TYPE_SPATIAL_CONTAINER_CREATE_INFO_EXT};
    createInfo.graphicsPresentation = XR_SPATIAL_CONTAINER_GRAPHICS_PRESENTATION_SELF_RENDERING_EXT;
    createInfo.suggestedBounds = kSuggestedBounds;
    XrSpatialContainerEXT handle = XR_NULL_HANDLE;
    XR_CHECK(_xrCreateSpatialContainerEXT(_session.get(), &createInfo, &handle));
    _container =
            XrSpatialContainerPtr(handle, XrSpatialContainerDeleter{_xrDestroySpatialContainerEXT});

    XrSpatialContainerSpaceCreateInfoEXT spaceInfo{XR_TYPE_SPATIAL_CONTAINER_SPACE_CREATE_INFO_EXT};
    spaceInfo.spatialContainer = handle;
    XrSpace space = XR_NULL_HANDLE;
    XR_CHECK(_xrCreateSpatialContainerSpaceEXT(_session.get(), &spaceInfo, &space));
    _containerSpace = XrSpacePtr(space);

    // The bounds mode must be set before the container is made visible. Bounded keeps the
    // Compose panel on screen (an immersive container hides it).
    XrSpatialContainerBoundsModeRequestInfoEXT modeInfo{
            XR_TYPE_SPATIAL_CONTAINER_BOUNDS_MODE_REQUEST_INFO_EXT};
    modeInfo.boundsMode = XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT;
    XR_CHECK(_xrRequestSpatialContainerBoundsModeEXT(handle, &modeInfo));
    XrSpatialContainerVisibleRequestInfoEXT visibleInfo{
            XR_TYPE_SPATIAL_CONTAINER_VISIBLE_REQUEST_INFO_EXT};
    visibleInfo.visible = XR_TRUE;
    XR_CHECK(_xrRequestSpatialContainerVisibleEXT(handle, &visibleInfo));

    XrSpatialContainerBoundsGetInfoEXT boundsInfo{XR_TYPE_SPATIAL_CONTAINER_BOUNDS_GET_INFO_EXT};
    XrSpatialContainerBoundsEXT bounds{XR_TYPE_SPATIAL_CONTAINER_BOUNDS_EXT};
    if (XR_SUCCEEDED(_xrGetSpatialContainerBoundsEXT(handle, &boundsInfo, &bounds)))
    {
        LOGI("Container created: %.2f x %.2f x %.2f m requested, %.2f x %.2f x %.2f m reported",
             kSuggestedBounds.width, kSuggestedBounds.height, kSuggestedBounds.depth,
             bounds.bounds.width, bounds.bounds.height, bounds.bounds.depth);
    }
    return true;
}

void XrApp::_destroyContainer()
{
    _target.reset();  // Its swapchain first.
    if (_rendering)
    {
        XrSpatialContainerEndInfoEXT endInfo{XR_TYPE_SPATIAL_CONTAINER_END_INFO_EXT};
        endInfo.spatialContainer = _container.get();
        _xrEndSpatialContainerRenderingEXT(_session.get(), &endInfo);
        _rendering = false;
    }
    _containerSpace.reset();
    _container.reset();
}

void XrApp::pollEvents(bool* exitRequested)
{
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(_instance.get(), &event) == XR_SUCCESS)
    {
        switch (event.type)
        {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
            {
                const auto& changed = *reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
                _sessionState = changed.state;
                LOGI("Session state %d", _sessionState);
                switch (_sessionState)
                {
                    // With spatial containers the session is not begun explicitly; frames are
                    // submitted per container (see hello_xr's spatial container program).
                    case XR_SESSION_STATE_IDLE:
                    case XR_SESSION_STATE_READY:
                        _sessionRunning = true;
                        break;
                    case XR_SESSION_STATE_STOPPING:
                        _sessionRunning = false;
                        break;
                    case XR_SESSION_STATE_EXITING:
                    case XR_SESSION_STATE_LOSS_PENDING:
                        _sessionRunning = false;
                        *exitRequested = true;
                        break;
                    default:
                        break;
                }
                break;
            }
            case XR_TYPE_EVENT_DATA_INSTANCE_LOSS_PENDING:
                *exitRequested = true;
                break;
            case XR_TYPE_EVENT_DATA_SPATIAL_DISCOVERY_RECOMMENDED_EXT:
                if (_planeTracker != nullptr)
                {
                    _planeTracker->onDiscoveryRecommended(
                            reinterpret_cast<const XrEventDataSpatialDiscoveryRecommendedEXT*>(
                                    &event)
                                    ->spatialContext);
                }
                break;
            default:
                _handleContainerEvent(event);
                break;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void XrApp::_handleContainerEvent(const XrEventDataBuffer& event)
{
    switch (event.type)
    {
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_VISIBLE_CHANGED_EXT:
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_INTERACTABLE_CHANGED_EXT:
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_BOUNDS_CHANGED_EXT:
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_VISIBLE_REQUEST_DENIED_EXT:
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_BOUNDS_MODE_REQUEST_DENIED_EXT:
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_CLOSED_EXT:
            break;
        default:
            return;
    }
    // Every container event starts with type, next, spatialContainer.
    const XrSpatialContainerEXT handle =
            reinterpret_cast<const XrEventDataSpatialContainerClosedEXT*>(&event)->spatialContainer;
    if (_container == nullptr || handle != _container.get()) return;

    switch (event.type)
    {
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_VISIBLE_CHANGED_EXT:
            _visible = reinterpret_cast<const XrEventDataSpatialContainerVisibleChangedEXT*>(&event)
                               ->visible == XR_TRUE;
            LOGI("Container visible: %d", _visible);
            break;
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_INTERACTABLE_CHANGED_EXT:
            _interactable =
                    reinterpret_cast<const XrEventDataSpatialContainerInteractableChangedEXT*>(
                            &event)
                            ->interactable == XR_TRUE;
            LOGI("Container interactable: %d", _interactable.load());
            if (_handInput != nullptr)
            {
                // Does hand data keep flowing without focus? The runtime decides what's
                // interactable; the hands are tracked regardless.
                for (int index = 0; index < 2; ++index)
                {
                    const HandState& hand = _handInput->hand(index);
                    LOGI("  %s hand: aim %d, joints %d, pinch gap %.1f mm", handName(index),
                         hand.aimValid, hand.jointsValid, hand.pinchGap * 1000.0f);
                }
            }
            break;
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_BOUNDS_CHANGED_EXT:
        {
            const auto& changed =
                    *reinterpret_cast<const XrEventDataSpatialContainerBoundsChangedEXT*>(&event);
            // The runtime sends this event repeatedly while the container moves or is resized:
            // only log when the bounds mode switches.
            if (changed.boundsMode != _boundsMode)
            {
                LOGI("Bounds mode: %s",
                     changed.boundsMode == XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT
                             ? "bounded"
                             : "immersive");
            }
            _boundsMode = changed.boundsMode;
            break;
        }
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_VISIBLE_REQUEST_DENIED_EXT:
            LOGI("Visibility request denied");
            break;
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_BOUNDS_MODE_REQUEST_DENIED_EXT:
            LOGI("Bounds mode request denied");
            break;
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_CLOSED_EXT:
            LOGI("Container closed by the user");
            _visible = false;
            _closed = true;
            break;
        default:
            break;
    }
}

void XrApp::_syncActions()
{
    if (_actionSet == nullptr) return;
    const XrActiveActionSet activeSet{_actionSet.get(), XR_NULL_PATH};
    XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &activeSet;
    xrSyncActions(_session.get(), &syncInfo);
}

float XrApp::_seconds(XrTime time) const
{
    return static_cast<float>(static_cast<double>(time - _startTime) * 1e-9);
}

void XrApp::_updateInteraction(XrTime time)
{
    if (_clearRequested.exchange(false))
    {
        LOGI("Clear requested from the Compose panel: removing %zu cubes", _placed.size());
        _placed.clear();
    }
    if (_immersiveRequested.exchange(false))
    {
        _requestBoundsMode(XR_SPATIAL_CONTAINER_BOUNDS_MODE_IMMERSIVE_EXT);
    }
    if (_planeTracker != nullptr) _planeTracker->update(_worldSpace.get(), time);
    _horizontalPlaneCount = 0;
    _verticalPlaneCount = 0;
    if (_planeTracker != nullptr)
    {
        for (const Plane& plane : _planeTracker->planes())
        {
            ++(plane.orientation == Plane::Orientation::Vertical ? _verticalPlaneCount
                                                                 : _horizontalPlaneCount);
        }
    }

    if (_handInput != nullptr)
    {
        const std::array<XrSpace, 2> aimSpaces{_aimSpaces[0].get(), _aimSpaces[1].get()};
        _handInput->update(_worldSpace.get(), time, aimSpaces);
    }
    if (_sceneMesh != nullptr)
    {
        static const std::vector<Plane> kNoPlanes;
        const auto start = std::chrono::steady_clock::now();
        XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
        if (XR_SUCCEEDED(xrLocateSpace(_viewSpace.get(), _worldSpace.get(), time, &head)) &&
            (head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) != 0)
        {
            _sceneMesh->request(_worldSpace.get(), head.pose.position, time,
                                _planeTracker != nullptr ? _planeTracker->planes() : kNoPlanes);
        }
        _meshData = _sceneMesh->latest();
        const SceneMeshStats stats = _sceneMesh->stats();
        if (stats.generation != _meshStats.generation || stats.state != _meshStats.state)
        {
            std::lock_guard<std::mutex> lock(_meshStatsMutex);
            _meshStats = stats;
        }
        if (!_loggedMeshHandoff && _meshData != nullptr)
        {
            LOGI("Scene mesh hand-off on the render thread: %.3f ms (request + latest + stats)",
                 std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start)
                         .count());
            _loggedMeshHandoff = true;
        }
    }
    // Without focus, the system's pointer is the only one acting: ours is hidden and ignored.
    const bool active = _inputActive();
    for (int index = 0; index < 2; ++index)
    {
        if (_handInput == nullptr) break;
        const HandState& hand = _handInput->hand(index);
        // Pinch trace, to work out the runtime's focus rule: every close and open, whatever the
        // focus, with what the container's state was at that moment.
        if (hand.pinching != _wasPinching[index])
        {
            LOGI("Pinch trace: %s hand %s, gap %.1f mm, aim %d, container interactable %d",
                 handName(index), hand.pinching ? "closed" : "opened", hand.pinchGap * 1000.0f,
                 hand.aimValid, _interactable.load());
            _wasPinching[index] = hand.pinching;
        }
        if (!active)
        {
            _pinchArmed[index] = false;
            if (hand.pinchStarted && !_loggedIgnoredPinch)
            {
                LOGI("Pinch ignored with the %s hand: container not interactable", handName(index));
                _loggedIgnoredPinch = true;
            }
        }
        else if (!hand.pinching)
        {
            _pinchArmed[index] = true;
        }
    }
    if (active) _loggedIgnoredPinch = false;
    _hitValid = {};
    _exitButton.visible = false;
    _exitButton.hovered = false;
    if (!active)
    {
        _placedCount = static_cast<int>(_placed.size());
        return;
    }

    const bool exitPressed = _updateExitButton(time);
    if (exitPressed) _requestBoundsMode(XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT);
    for (int index = 0; index < 2; ++index)
    {
        if (_handInput == nullptr || _planeTracker == nullptr) continue;
        const HandState& hand = _handInput->hand(index);
        if (!hand.aimValid) continue;
        const bool pinchStarted = hand.pinchStarted && _pinchArmed[index];
        _hitValid[index] = _planeTracker->raycast(hand.rayOrigin, hand.rayDirection, &_hits[index]);
        // The exit button is in front of any plane behind it, and takes the right hand's pinch.
        if (index == 1 && _exitButton.hovered &&
            (!_hitValid[index] || _exitButton.distance < _hits[index].distance))
        {
            _hitValid[index] = true;
            _hits[index] = {Plane::Orientation::Vertical, _exitButton.hitPoint, _exitButton.normal,
                            _exitButton.distance};
            continue;
        }
        // Cubes rest on horizontal planes; the ray still stops on walls.
        if (pinchStarted && _hitValid[index] &&
            _hits[index].orientation == Plane::Orientation::Horizontal)
        {
            if (_placed.size() >= kMaxPlaced) _placed.erase(_placed.begin());  // Oldest first.
            _placed.push_back({_hits[index].point, time});
            LOGI("Pinch with the %s hand: cube placed at (%.2f, %.2f, %.2f), %zu in total",
                 handName(index), _hits[index].point.x, _hits[index].point.y, _hits[index].point.z,
                 _placed.size());
        }
        else if (pinchStarted)
        {
            LOGI("Pinch with the %s hand, not on a horizontal plane", handName(index));
        }
    }
    _placedCount = static_cast<int>(_placed.size());
}

bool XrApp::_inputActive() const
{
    return _interactable || _boundsMode == XR_SPATIAL_CONTAINER_BOUNDS_MODE_IMMERSIVE_EXT;
}

bool XrApp::_updateExitButton(XrTime time)
{
    _exitButton.visible = false;
    _exitButton.hovered = false;
    if (_boundsMode != XR_SPATIAL_CONTAINER_BOUNDS_MODE_IMMERSIVE_EXT || _handInput == nullptr)
    {
        return false;
    }
    const HandState& left = _handInput->hand(0);
    if (!left.palmValid) return false;

    XrSpaceLocation head{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(xrLocateSpace(_viewSpace.get(), _worldSpace.get(), time, &head)) ||
        (head.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT) == 0)
    {
        return false;
    }
    // Shown only while the left palm faces the head, like a wrist menu.
    const XrVector3f toHead = normalize(head.pose.position - left.palmCenter);
    if (dot(left.palmNormal, toHead) < kExitMinFacing) return false;

    ExitButton& button = _exitButton;
    button.visible = true;
    button.center = left.palmCenter + left.palmNormal * kExitOffset;
    button.normal = normalize(head.pose.position - button.center);
    button.right = normalize(cross(XrVector3f{0.0f, 1.0f, 0.0f}, button.normal));
    button.up = cross(button.normal, button.right);

    const HandState& right = _handInput->hand(1);
    if (!right.aimValid) return false;
    const float facing = dot(right.rayDirection, button.normal);
    if (facing >= 0.0f) return false;  // The ray must come toward the front of the button.
    const float t = dot(button.center - right.rayOrigin, button.normal) / facing;
    if (t <= 0.0f) return false;
    const XrVector3f point = right.rayOrigin + right.rayDirection * t;
    const XrVector3f local = point - button.center;
    if (std::fabs(dot(local, button.right)) > kExitHalf ||
        std::fabs(dot(local, button.up)) > kExitHalf)
    {
        return false;
    }
    button.hovered = true;
    button.distance = t;
    button.hitPoint = point;
    if (right.pinchStarted && _pinchArmed[1])
    {
        LOGI("Exit button pinched: leaving immersive mode");
        return true;
    }
    return false;
}

void XrApp::_updateRenderingState()
{
    if (_container == nullptr) return;
    if (_visible && !_rendering)
    {
        XrSpatialContainerBeginInfoEXT beginInfo{XR_TYPE_SPATIAL_CONTAINER_BEGIN_INFO_EXT};
        beginInfo.spatialContainer = _container.get();
        beginInfo.primaryViewConfigurationType = _viewConfigType;
        if (XR_SUCCEEDED(_xrBeginSpatialContainerRenderingEXT(_session.get(), &beginInfo)))
        {
            _rendering = true;
            LOGI("Container rendering started");
        }
    }
    else if (!_visible && _rendering)
    {
        XrSpatialContainerEndInfoEXT endInfo{XR_TYPE_SPATIAL_CONTAINER_END_INFO_EXT};
        endInfo.spatialContainer = _container.get();
        _xrEndSpatialContainerRenderingEXT(_session.get(), &endInfo);
        _rendering = false;
        LOGI("Container rendering stopped");
    }
    if (_closed)
    {
        _destroyContainer();
        LOGI("Container closed, finishing the activity");
        jclass cls = _env->GetObjectClass(_activity);
        _env->CallVoidMethod(_activity, _env->GetMethodID(cls, "finish", "()V"));
        _env->DeleteLocalRef(cls);
    }
}

SceneInput XrApp::_buildSceneInput(float timeSeconds) const
{
    SceneInput input;
    input.timeSeconds = timeSeconds;
    if (_planeTracker != nullptr)
    {
        for (const Plane& plane : _planeTracker->planes())
        {
            const XrVector3f u = plane.axisU * plane.halfU, v = plane.axisV * plane.halfV;
            input.planes.push_back({{plane.center - u - v, plane.center + u - v,
                                     plane.center + u + v, plane.center - u + v},
                                    plane.orientation == Plane::Orientation::Vertical});
        }
    }
    if (_handInput != nullptr)
    {
        for (int index = 0; index < 2; ++index)
        {
            const HandState& hand = _handInput->hand(index);
            SceneRay& ray = input.rays[index];
            ray.visible = hand.aimValid && _inputActive();
            if (!ray.visible) continue;
            ray.origin = hand.rayOrigin;
            ray.hit = _hitValid[index];
            ray.end =
                    ray.hit ? _hits[index].point : hand.rayOrigin + hand.rayDirection * kRayLength;
            ray.hitNormal = _hits[index].normal;
            ray.pinching = hand.pinching;
        }
    }
    for (const PlacedCube& cube : _placed)
        input.cubes.push_back({cube.base, _seconds(cube.placedAt)});
    if (_meshData != nullptr)
    {
        input.mesh = {_meshVisible, _meshData};
    }
    if (_exitButton.visible)
    {
        const XrVector3f r = _exitButton.right * kExitHalf, u = _exitButton.up * kExitHalf;
        const XrVector3f c = _exitButton.center;
        input.exitButton = {
                true, _exitButton.hovered, {c - r - u, c + r - u, c + r + u, c - r + u}};
    }
    return input;
}

bool XrApp::_renderContainer(XrTime displayTime, ContainerSubmission* out)
{
    XrSpatialContainerViewLocateInfoEXT viewLocateInfo{
            XR_TYPE_SPATIAL_CONTAINER_VIEW_LOCATE_INFO_EXT};
    viewLocateInfo.viewConfigurationType = _viewConfigType;
    viewLocateInfo.space = _containerSpace.get();
    viewLocateInfo.spatialContainer = _container.get();
    XrSpatialContainerViewsLocateInfoEXT locateInfo{
            XR_TYPE_SPATIAL_CONTAINER_VIEWS_LOCATE_INFO_EXT};
    locateInfo.displayTime = displayTime;
    locateInfo.viewLocateInfoCount = 1;
    locateInfo.viewLocateInfos = &viewLocateInfo;
    XrSpatialContainerViewStateEXT viewState{XR_TYPE_SPATIAL_CONTAINER_VIEW_STATE_EXT};
    std::array<XrView, 2> views{XrView{XR_TYPE_VIEW}, XrView{XR_TYPE_VIEW}};

    constexpr XrViewStateFlags kPoseValid =
            XR_VIEW_STATE_POSITION_VALID_BIT | XR_VIEW_STATE_ORIENTATION_VALID_BIT;
    // frameState.shouldRender is not used: with spatial containers the session stays IDLE
    // (it is never begun), so the container's shouldSubmitLayers decides instead.
    const XrResult locateResult =
            _xrLocateSpatialContainerViewsEXT(_session.get(), &locateInfo, 1, &viewState,
                                              static_cast<uint32_t>(views.size()), views.data());
    const bool canSubmit = XR_SUCCEEDED(locateResult) && viewState.shouldSubmitLayers == XR_TRUE &&
                           (viewState.viewStateFlags & kPoseValid) == kPoseValid;
    if (canSubmit != _lastCanSubmit)
    {
        LOGI("Container views: result %d, shouldSubmitLayers %d, flags 0x%llx, extent %dx%d",
             locateResult, viewState.shouldSubmitLayers,
             static_cast<unsigned long long>(viewState.viewStateFlags),
             viewState.recommendedImageExtent.width, viewState.recommendedImageExtent.height);
        _lastCanSubmit = canSubmit;
    }
    if (!canSubmit) return false;

    // Where the world is in the container's space this frame: everything is drawn through it.
    XrSpaceLocation worldLocation{XR_TYPE_SPACE_LOCATION};
    constexpr XrSpaceLocationFlags kValid =
            XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    const bool worldLocated = XR_SUCCEEDED(xrLocateSpace(_worldSpace.get(), _containerSpace.get(),
                                                         displayTime, &worldLocation)) &&
                              (worldLocation.locationFlags & kValid) == kValid;
    if (worldLocated != _worldLocated)
    {
        LOGI("World space %s in the container space", worldLocated ? "located" : "not located");
        _worldLocated = worldLocated;
    }
    if (!worldLocated) return false;

    uint32_t eyeWidth = viewState.recommendedImageExtent.width;
    uint32_t eyeHeight = viewState.recommendedImageExtent.height;
    if (eyeWidth == 0 || eyeHeight == 0)
    {
        eyeWidth = _configViews[0].recommendedImageRectWidth;
        eyeHeight = _configViews[0].recommendedImageRectHeight;
    }
    if (!_target->ensureSwapchains(_session.get(), eyeWidth, eyeHeight)) return false;

    SceneInput input = _buildSceneInput(_seconds(displayTime));
    input.worldToContainer = Mat4::fromPose(worldLocation.pose);
    SceneDraws draws;
    buildScene(input, &draws);

    const EyeViews eyes = buildEyeViews(views, eyeWidth, eyeHeight);
    for (uint32_t eye = 0; eye < views.size(); ++eye)
    {
        out->views[eye].pose = views[eye].pose;
        out->views[eye].fov = views[eye].fov;
    }
    if (!_target->render(eyes, draws, out->views)) return false;

    out->viewConfig.viewConfigurationType = _viewConfigType;
    out->projection.next = &out->viewConfig;
    out->projection.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    out->projection.space = _containerSpace.get();
    out->projection.viewCount = static_cast<uint32_t>(out->views.size());
    out->projection.views = out->views.data();
    out->layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out->projection);
    return true;
}

void XrApp::renderFrame()
{
    XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frameState{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(_session.get(), &waitInfo, &frameState))) return;
    const XrTime time = frameState.predictedDisplayTime;
    if (_startTime == 0) _startTime = time;

    _syncActions();
    _updateInteraction(time);
    _updateRenderingState();

    XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(_session.get(), &beginInfo))) return;

    ContainerSubmission submission;
    XrSpatialContainerLayerEXT containerLayer{XR_TYPE_SPATIAL_CONTAINER_LAYER_EXT};
    uint32_t containerLayerCount = 0;
    if (_rendering)
    {
        const bool hasLayer = _renderContainer(time, &submission);
        // No clipping: planes, rays and cubes are drawn around the user, beyond the box.
        submission.clipping.volumeClipping = XR_SPATIAL_CONTAINER_VOLUME_CLIPPING_NONE_EXT;
        containerLayer.next = &submission.clipping;
        containerLayer.spatialContainer = _container.get();
        containerLayer.retainPreviousSubmission = hasLayer ? XR_FALSE : XR_TRUE;
        containerLayer.layerCount = hasLayer ? 1 : 0;
        containerLayer.layers = hasLayer ? &submission.layer : nullptr;
        containerLayerCount = 1;
    }

    XrSpatialContainerLayerFrameEndInfoEXT containerEndInfo{
            XR_TYPE_SPATIAL_CONTAINER_LAYER_FRAME_END_INFO_EXT};
    containerEndInfo.containerLayerCount = containerLayerCount;
    containerEndInfo.containerLayers = containerLayerCount > 0 ? &containerLayer : nullptr;

    XrFrameEndInfo endInfo{XR_TYPE_FRAME_END_INFO};
    endInfo.next = &containerEndInfo;
    endInfo.displayTime = time;
    endInfo.environmentBlendMode = _blendMode;
    endInfo.layerCount = 0;  // Container content is submitted through containerEndInfo.
    const XrResult result = xrEndFrame(_session.get(), &endInfo);
    if (XR_FAILED(result)) LOGE("xrEndFrame failed: %d", result);
}

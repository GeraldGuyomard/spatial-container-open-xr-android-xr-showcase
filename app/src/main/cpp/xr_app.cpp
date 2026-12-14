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
#include <cmath>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#define XR_CHECK(call)                                                         \
    do                                                                         \
    {                                                                          \
        XrResult result_ = (call);                                             \
        if (XR_FAILED(result_))                                                \
        {                                                                      \
            LOGE("%s failed: %d (%s:%d)", #call, result_, __FILE__, __LINE__); \
            return false;                                                      \
        }                                                                      \
    } while (false)

namespace
{

// As large as the room: the runtime grants what it allows (3.57 m on the Aura). Content is drawn
// beyond the box anyway, since the layer turns volume clipping off.
constexpr XrExtent3Df kSuggestedBounds = {8.0f, 3.0f, 8.0f};
// Length of the ray when it hits nothing.
constexpr float kRayLength = 2.0f;

template <typename T>
bool LoadFunction(XrInstance instance, const char* name, T* function)
{
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name,
                                        reinterpret_cast<PFN_xrVoidFunction*>(function))))
    {
        LOGE("Missing OpenXR function %s", name);
        return false;
    }
    return true;
}

bool HasExtension(const std::vector<XrExtensionProperties>& extensions, std::string_view name)
{
    return std::any_of(extensions.begin(), extensions.end(),
                       [name](const auto& extension)
                       {
                           return name == extension.extensionName;
                       });
}

// Copies `text` into a fixed-size name field of an OpenXR struct, truncated and null-terminated.
void CopyName(std::span<char> field, std::string_view text)
{
    const size_t length = text.copy(field.data(), field.size() - 1);
    field[length] = '\0';
}

const char* HandName(int hand)
{
    return hand == 0 ? "left" : "right";
}

}  // namespace

XrApp::~XrApp()
{
    // Ends rendering of the container if it is still open. Everything else is released by the
    // members' destructors, in the order documented in xr_app.h.
    DestroyContainer();
}

bool XrApp::Initialize()
{
    JNIEnv* env = nullptr;
    if (vm_->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
    env_ = AttachedJniEnvPtr(env, JniDetachDeleter{vm_});

    renderer_ = std::make_unique<Renderer>(vm_);
    if (!CreateInstance() || !InitializeSystem() ||
        !renderer_->Initialize(instance_.get(), systemId_) || !CreateSession() ||
        !CreateWorldSpace())
    {
        return false;
    }

    // Planes and hands are optional: without them (no extension, permission denied) the app
    // still runs and says so in the log.
    if (hasPlaneTracking_)
    {
        planeTracker_ = std::make_unique<PlaneTracker>();
        if (!planeTracker_->Initialize(instance_.get(), systemId_, session_.get()))
        {
            planeTracker_.reset();
        }
    }
    else
    {
        LOGE("Plane tracking extensions are missing: planes are off");
    }
    // The aim rays don't need hand tracking: only the pinch does.
    handInput_ = std::make_unique<HandInput>();
    if (!hasHandTracking_)
    {
        LOGE("%s is missing: pinch is off", XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    }
    else
    {
        handInput_->Initialize(instance_.get(), session_.get());
    }

    target_ = renderer_->CreateTarget();
    return CreateContainer();
}

bool XrApp::CreateInstance()
{
    PFN_xrInitializeLoaderKHR initializeLoader = nullptr;
    if (!LoadFunction(XR_NULL_HANDLE, "xrInitializeLoaderKHR", &initializeLoader)) return false;
    XrLoaderInitInfoAndroidKHR loaderInfo{XR_TYPE_LOADER_INIT_INFO_ANDROID_KHR};
    loaderInfo.applicationVM = vm_;
    loaderInfo.applicationContext = activity_;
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
        if (!HasExtension(available, name))
        {
            LOGE("Required extension %s is not supported", name);
            return false;
        }
    }
    hasHandInteraction_ = HasExtension(available, XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    if (hasHandInteraction_) extensions.push_back(XR_EXT_HAND_INTERACTION_EXTENSION_NAME);
    hasHandTracking_ = HasExtension(available, XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    if (hasHandTracking_) extensions.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    hasPlaneTracking_ =
            std::all_of(kPlaneTrackingExtensions.begin(), kPlaneTrackingExtensions.end(),
                        [&](const char* name)
                        {
                            return HasExtension(available, name);
                        });
    if (hasPlaneTracking_)
    {
        for (const char* name : kPlaneTrackingExtensions) extensions.push_back(name);
    }

    XrInstanceCreateInfoAndroidKHR androidInfo{XR_TYPE_INSTANCE_CREATE_INFO_ANDROID_KHR};
    androidInfo.applicationVM = vm_;
    androidInfo.applicationActivity = activity_;

    XrInstanceCreateInfo createInfo{XR_TYPE_INSTANCE_CREATE_INFO};
    createInfo.next = &androidInfo;
    CopyName(createInfo.applicationInfo.applicationName, "SpatialContainerDemo");
    createInfo.applicationInfo.applicationVersion = 1;
    CopyName(createInfo.applicationInfo.engineName, "Dawn");
    createInfo.applicationInfo.apiVersion = XR_API_VERSION_1_1;
    createInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    createInfo.enabledExtensionNames = extensions.data();
    XrInstance instance = XR_NULL_HANDLE;
    XR_CHECK(xrCreateInstance(&createInfo, &instance));
    instance_ = XrInstancePtr(instance);

    return LoadFunction(instance_.get(), "xrCreateSpatialContainerEXT",
                        &xrCreateSpatialContainerEXT_) &&
           LoadFunction(instance_.get(), "xrDestroySpatialContainerEXT",
                        &xrDestroySpatialContainerEXT_) &&
           LoadFunction(instance_.get(), "xrCreateSpatialContainerSpaceEXT",
                        &xrCreateSpatialContainerSpaceEXT_) &&
           LoadFunction(instance_.get(), "xrRequestSpatialContainerVisibleEXT",
                        &xrRequestSpatialContainerVisibleEXT_) &&
           LoadFunction(instance_.get(), "xrRequestSpatialContainerBoundsModeEXT",
                        &xrRequestSpatialContainerBoundsModeEXT_) &&
           LoadFunction(instance_.get(), "xrGetSpatialContainerBoundsEXT",
                        &xrGetSpatialContainerBoundsEXT_) &&
           LoadFunction(instance_.get(),
                        "xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT",
                        &xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT_) &&
           LoadFunction(instance_.get(), "xrBeginSpatialContainerRenderingEXT",
                        &xrBeginSpatialContainerRenderingEXT_) &&
           LoadFunction(instance_.get(), "xrEndSpatialContainerRenderingEXT",
                        &xrEndSpatialContainerRenderingEXT_) &&
           LoadFunction(instance_.get(), "xrLocateSpatialContainerViewsEXT",
                        &xrLocateSpatialContainerViewsEXT_);
}

bool XrApp::InitializeSystem()
{
    XrSystemGetInfo systemInfo{XR_TYPE_SYSTEM_GET_INFO};
    systemInfo.formFactor = XR_FORM_FACTOR_HEAD_MOUNTED_DISPLAY;
    XR_CHECK(xrGetSystem(instance_.get(), &systemInfo, &systemId_));

    XrSystemSpatialContainerPropertiesEXT containerProperties{
            XR_TYPE_SYSTEM_SPATIAL_CONTAINER_PROPERTIES_EXT};
    XrSystemProperties systemProperties{XR_TYPE_SYSTEM_PROPERTIES};
    systemProperties.next = &containerProperties;
    XR_CHECK(xrGetSystemProperties(instance_.get(), systemId_, &systemProperties));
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
    XR_CHECK(xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT_(
            instance_.get(), systemId_, 0, &count, nullptr));
    std::vector<XrSpatialContainerGraphicsPresentationEXT> presentations(count);
    XR_CHECK(xrEnumerateSupportedSpatialContainerGraphicsPresentationsEXT_(
            instance_.get(), systemId_, count, &count, presentations.data()));
    if (std::find(presentations.begin(), presentations.end(),
                  XR_SPATIAL_CONTAINER_GRAPHICS_PRESENTATION_SELF_RENDERING_EXT) ==
        presentations.end())
    {
        LOGE("Self-rendering spatial containers are not supported");
        return false;
    }

    XR_CHECK(xrEnumerateViewConfigurationViews(instance_.get(), systemId_, viewConfigType_, 0,
                                               &count, nullptr));
    configViews_.assign(count, {XR_TYPE_VIEW_CONFIGURATION_VIEW});
    XR_CHECK(xrEnumerateViewConfigurationViews(instance_.get(), systemId_, viewConfigType_, count,
                                               &count, configViews_.data()));
    if (configViews_.size() != 2)
    {
        LOGE("Expected a stereo view configuration, got %zu views", configViews_.size());
        return false;
    }

    XR_CHECK(xrEnumerateEnvironmentBlendModes(instance_.get(), systemId_, viewConfigType_, 0,
                                              &count, nullptr));
    std::vector<XrEnvironmentBlendMode> blendModes(count);
    XR_CHECK(xrEnumerateEnvironmentBlendModes(instance_.get(), systemId_, viewConfigType_, count,
                                              &count, blendModes.data()));
    // Prefer modes that keep the real world visible around the container.
    for (XrEnvironmentBlendMode preferred :
         {XR_ENVIRONMENT_BLEND_MODE_ALPHA_BLEND, XR_ENVIRONMENT_BLEND_MODE_ADDITIVE,
          XR_ENVIRONMENT_BLEND_MODE_OPAQUE})
    {
        if (std::find(blendModes.begin(), blendModes.end(), preferred) != blendModes.end())
        {
            blendMode_ = preferred;
            break;
        }
    }
    LOGI("Environment blend mode: %d", blendMode_);
    return true;
}

bool XrApp::CreateSession()
{
    XrSessionCreateInfoSpatialContainersEXT containersInfo{
            XR_TYPE_SESSION_CREATE_INFO_SPATIAL_CONTAINERS_EXT};
    containersInfo.next = renderer_->SessionBinding();
    XrSessionCreateInfo createInfo{XR_TYPE_SESSION_CREATE_INFO};
    createInfo.next = &containersInfo;
    createInfo.systemId = systemId_;
    XrSession session = XR_NULL_HANDLE;
    XR_CHECK(xrCreateSession(instance_.get(), &createInfo, &session));
    session_ = XrSessionPtr(session);

    CreateActions();
    return true;
}

void XrApp::CreateActions()
{
    XrActionSetCreateInfo actionSetInfo{XR_TYPE_ACTION_SET_CREATE_INFO};
    CopyName(actionSetInfo.actionSetName, "pointing");
    CopyName(actionSetInfo.localizedActionSetName, "Pointing");
    XrActionSet actionSet = XR_NULL_HANDLE;
    if (XR_FAILED(xrCreateActionSet(instance_.get(), &actionSetInfo, &actionSet))) return;
    actionSet_ = XrActionSetPtr(actionSet);

    xrStringToPath(instance_.get(), "/user/hand/left", &handPaths_[0]);
    xrStringToPath(instance_.get(), "/user/hand/right", &handPaths_[1]);

    XrActionCreateInfo actionInfo{XR_TYPE_ACTION_CREATE_INFO};
    actionInfo.countSubactionPaths = static_cast<uint32_t>(handPaths_.size());
    actionInfo.subactionPaths = handPaths_.data();
    actionInfo.actionType = XR_ACTION_TYPE_POSE_INPUT;
    CopyName(actionInfo.actionName, "aim");
    CopyName(actionInfo.localizedActionName, "Aim");
    if (XR_FAILED(xrCreateAction(actionSet_.get(), &actionInfo, &aimAction_))) return;

    // Only the aim pose is bound: the pinch comes from the hand joints (HandInput).
    auto suggest = [this](const char* profile)
    {
        XrPath profilePath;
        xrStringToPath(instance_.get(), profile, &profilePath);
        std::vector<XrActionSuggestedBinding> bindings;
        for (const char* hand : {"left", "right"})
        {
            XrPath aim;
            xrStringToPath(instance_.get(),
                           (std::string("/user/hand/") + hand + "/input/aim/pose").c_str(), &aim);
            bindings.push_back({aimAction_, aim});
        }
        XrInteractionProfileSuggestedBinding suggested{
                XR_TYPE_INTERACTION_PROFILE_SUGGESTED_BINDING};
        suggested.interactionProfile = profilePath;
        suggested.countSuggestedBindings = static_cast<uint32_t>(bindings.size());
        suggested.suggestedBindings = bindings.data();
        if (XR_FAILED(xrSuggestInteractionProfileBindings(instance_.get(), &suggested)))
        {
            LOGE("Bindings rejected for %s", profile);
        }
    };
    suggest("/interaction_profiles/khr/simple_controller");
    if (hasHandInteraction_) suggest("/interaction_profiles/ext/hand_interaction_ext");

    for (int hand = 0; hand < 2; ++hand)
    {
        XrActionSpaceCreateInfo spaceInfo{XR_TYPE_ACTION_SPACE_CREATE_INFO};
        spaceInfo.action = aimAction_;
        spaceInfo.subactionPath = handPaths_[hand];
        spaceInfo.poseInActionSpace.orientation.w = 1.0f;
        XrSpace space = XR_NULL_HANDLE;
        if (XR_SUCCEEDED(xrCreateActionSpace(session_.get(), &spaceInfo, &space)))
        {
            aimSpaces_[hand] = XrSpacePtr(space);
        }
    }

    const std::array<XrActionSet, 1> actionSets{actionSet_.get()};
    XrSessionActionSetsAttachInfo attachInfo{XR_TYPE_SESSION_ACTION_SETS_ATTACH_INFO};
    attachInfo.countActionSets = static_cast<uint32_t>(actionSets.size());
    attachInfo.actionSets = actionSets.data();
    xrAttachSessionActionSets(session_.get(), &attachInfo);
}

bool XrApp::CreateWorldSpace()
{
    // LOCAL: fixed in the room and gravity-aligned (+Y up), unlike the container's space.
    XrReferenceSpaceCreateInfo createInfo{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    createInfo.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    createInfo.poseInReferenceSpace.orientation.w = 1.0f;
    XrSpace space = XR_NULL_HANDLE;
    XR_CHECK(xrCreateReferenceSpace(session_.get(), &createInfo, &space));
    worldSpace_ = XrSpacePtr(space);
    return true;
}

bool XrApp::CreateContainer()
{
    XrSpatialContainerCreateInfoEXT createInfo{XR_TYPE_SPATIAL_CONTAINER_CREATE_INFO_EXT};
    createInfo.graphicsPresentation = XR_SPATIAL_CONTAINER_GRAPHICS_PRESENTATION_SELF_RENDERING_EXT;
    createInfo.suggestedBounds = kSuggestedBounds;
    XrSpatialContainerEXT handle = XR_NULL_HANDLE;
    XR_CHECK(xrCreateSpatialContainerEXT_(session_.get(), &createInfo, &handle));
    container_ =
            XrSpatialContainerPtr(handle, XrSpatialContainerDeleter{xrDestroySpatialContainerEXT_});

    XrSpatialContainerSpaceCreateInfoEXT spaceInfo{XR_TYPE_SPATIAL_CONTAINER_SPACE_CREATE_INFO_EXT};
    spaceInfo.spatialContainer = handle;
    XrSpace space = XR_NULL_HANDLE;
    XR_CHECK(xrCreateSpatialContainerSpaceEXT_(session_.get(), &spaceInfo, &space));
    containerSpace_ = XrSpacePtr(space);

    // The bounds mode must be set before the container is made visible. Bounded keeps the
    // Compose panel on screen (an immersive container hides it).
    XrSpatialContainerBoundsModeRequestInfoEXT modeInfo{
            XR_TYPE_SPATIAL_CONTAINER_BOUNDS_MODE_REQUEST_INFO_EXT};
    modeInfo.boundsMode = XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT;
    XR_CHECK(xrRequestSpatialContainerBoundsModeEXT_(handle, &modeInfo));
    XrSpatialContainerVisibleRequestInfoEXT visibleInfo{
            XR_TYPE_SPATIAL_CONTAINER_VISIBLE_REQUEST_INFO_EXT};
    visibleInfo.visible = XR_TRUE;
    XR_CHECK(xrRequestSpatialContainerVisibleEXT_(handle, &visibleInfo));

    XrSpatialContainerBoundsGetInfoEXT boundsInfo{XR_TYPE_SPATIAL_CONTAINER_BOUNDS_GET_INFO_EXT};
    XrSpatialContainerBoundsEXT bounds{XR_TYPE_SPATIAL_CONTAINER_BOUNDS_EXT};
    if (XR_SUCCEEDED(xrGetSpatialContainerBoundsEXT_(handle, &boundsInfo, &bounds)))
    {
        LOGI("Container created: %.2f x %.2f x %.2f m requested, %.2f x %.2f x %.2f m reported",
             kSuggestedBounds.width, kSuggestedBounds.height, kSuggestedBounds.depth,
             bounds.bounds.width, bounds.bounds.height, bounds.bounds.depth);
    }
    return true;
}

void XrApp::DestroyContainer()
{
    target_.reset();  // Its swapchain first.
    if (rendering_)
    {
        XrSpatialContainerEndInfoEXT endInfo{XR_TYPE_SPATIAL_CONTAINER_END_INFO_EXT};
        endInfo.spatialContainer = container_.get();
        xrEndSpatialContainerRenderingEXT_(session_.get(), &endInfo);
        rendering_ = false;
    }
    containerSpace_.reset();
    container_.reset();
}

void XrApp::PollEvents(bool* exitRequested)
{
    XrEventDataBuffer event{XR_TYPE_EVENT_DATA_BUFFER};
    while (xrPollEvent(instance_.get(), &event) == XR_SUCCESS)
    {
        switch (event.type)
        {
            case XR_TYPE_EVENT_DATA_SESSION_STATE_CHANGED:
            {
                const auto& changed = *reinterpret_cast<XrEventDataSessionStateChanged*>(&event);
                sessionState_ = changed.state;
                LOGI("Session state %d", sessionState_);
                switch (sessionState_)
                {
                    // With spatial containers the session is not begun explicitly; frames are
                    // submitted per container (see hello_xr's spatial container program).
                    case XR_SESSION_STATE_IDLE:
                    case XR_SESSION_STATE_READY:
                        sessionRunning_ = true;
                        break;
                    case XR_SESSION_STATE_STOPPING:
                        sessionRunning_ = false;
                        break;
                    case XR_SESSION_STATE_EXITING:
                    case XR_SESSION_STATE_LOSS_PENDING:
                        sessionRunning_ = false;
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
                if (planeTracker_ != nullptr)
                {
                    planeTracker_->OnDiscoveryRecommended(
                            reinterpret_cast<const XrEventDataSpatialDiscoveryRecommendedEXT*>(
                                    &event)
                                    ->spatialContext);
                }
                break;
            default:
                HandleContainerEvent(event);
                break;
        }
        event = {XR_TYPE_EVENT_DATA_BUFFER};
    }
}

void XrApp::HandleContainerEvent(const XrEventDataBuffer& event)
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
    if (container_ == nullptr || handle != container_.get()) return;

    switch (event.type)
    {
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_VISIBLE_CHANGED_EXT:
            visible_ = reinterpret_cast<const XrEventDataSpatialContainerVisibleChangedEXT*>(&event)
                               ->visible == XR_TRUE;
            LOGI("Container visible: %d", visible_);
            break;
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_INTERACTABLE_CHANGED_EXT:
            interactable_ =
                    reinterpret_cast<const XrEventDataSpatialContainerInteractableChangedEXT*>(
                            &event)
                            ->interactable == XR_TRUE;
            LOGI("Container interactable: %d", interactable_);
            break;
        case XR_TYPE_EVENT_DATA_SPATIAL_CONTAINER_BOUNDS_CHANGED_EXT:
        {
            const auto& changed =
                    *reinterpret_cast<const XrEventDataSpatialContainerBoundsChangedEXT*>(&event);
            // The runtime sends this event repeatedly while the container moves or is resized:
            // only log when the bounds mode switches.
            if (changed.boundsMode != boundsMode_)
            {
                LOGI("Bounds mode: %s",
                     changed.boundsMode == XR_SPATIAL_CONTAINER_BOUNDS_MODE_BOUNDED_EXT
                             ? "bounded"
                             : "immersive");
            }
            boundsMode_ = changed.boundsMode;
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
            visible_ = false;
            closed_ = true;
            break;
        default:
            break;
    }
}

void XrApp::SyncActions()
{
    if (actionSet_ == nullptr) return;
    const XrActiveActionSet activeSet{actionSet_.get(), XR_NULL_PATH};
    XrActionsSyncInfo syncInfo{XR_TYPE_ACTIONS_SYNC_INFO};
    syncInfo.countActiveActionSets = 1;
    syncInfo.activeActionSets = &activeSet;
    xrSyncActions(session_.get(), &syncInfo);
}

float XrApp::Seconds(XrTime time) const
{
    return static_cast<float>(static_cast<double>(time - startTime_) * 1e-9);
}

void XrApp::UpdateInteraction(XrTime time)
{
    if (clearRequested_.exchange(false))
    {
        LOGI("Clear requested from the Compose panel: removing %zu cubes", placed_.size());
        placed_.clear();
    }
    if (planeTracker_ != nullptr) planeTracker_->Update(worldSpace_.get(), time);
    planeCount_ = planeTracker_ != nullptr ? static_cast<int>(planeTracker_->planes().size()) : 0;

    if (handInput_ != nullptr)
    {
        const std::array<XrSpace, 2> aimSpaces{aimSpaces_[0].get(), aimSpaces_[1].get()};
        handInput_->Update(worldSpace_.get(), time, aimSpaces);
    }
    for (int index = 0; index < 2; ++index)
    {
        hitValid_[index] = false;
        if (handInput_ == nullptr || planeTracker_ == nullptr) continue;
        const HandState& hand = handInput_->hand(index);
        if (!hand.aimValid) continue;
        hitValid_[index] = planeTracker_->Raycast(hand.rayOrigin, hand.rayDirection, &hits_[index]);
        if (hand.pinchStarted && hitValid_[index])
        {
            if (placed_.size() >= kMaxPlaced) placed_.erase(placed_.begin());  // Oldest first.
            placed_.push_back({hits_[index].point, time});
            LOGI("Pinch with the %s hand: cube placed at (%.2f, %.2f, %.2f), %zu in total",
                 HandName(index), hits_[index].point.x, hits_[index].point.y, hits_[index].point.z,
                 placed_.size());
        }
        else if (hand.pinchStarted)
        {
            LOGI("Pinch with the %s hand, not on a plane", HandName(index));
        }
    }
    placedCount_ = static_cast<int>(placed_.size());
}

void XrApp::UpdateRenderingState()
{
    if (container_ == nullptr) return;
    if (visible_ && !rendering_)
    {
        XrSpatialContainerBeginInfoEXT beginInfo{XR_TYPE_SPATIAL_CONTAINER_BEGIN_INFO_EXT};
        beginInfo.spatialContainer = container_.get();
        beginInfo.primaryViewConfigurationType = viewConfigType_;
        if (XR_SUCCEEDED(xrBeginSpatialContainerRenderingEXT_(session_.get(), &beginInfo)))
        {
            rendering_ = true;
            LOGI("Container rendering started");
        }
    }
    else if (!visible_ && rendering_)
    {
        XrSpatialContainerEndInfoEXT endInfo{XR_TYPE_SPATIAL_CONTAINER_END_INFO_EXT};
        endInfo.spatialContainer = container_.get();
        xrEndSpatialContainerRenderingEXT_(session_.get(), &endInfo);
        rendering_ = false;
        LOGI("Container rendering stopped");
    }
    if (closed_)
    {
        DestroyContainer();
        LOGI("Container closed, finishing the activity");
        jclass cls = env_->GetObjectClass(activity_);
        env_->CallVoidMethod(activity_, env_->GetMethodID(cls, "finish", "()V"));
        env_->DeleteLocalRef(cls);
    }
}

SceneInput XrApp::BuildSceneInput(float timeSeconds) const
{
    SceneInput input;
    input.timeSeconds = timeSeconds;
    if (planeTracker_ != nullptr)
    {
        for (const Plane& plane : planeTracker_->planes())
        {
            const XrVector3f u = plane.axisU * plane.halfU, v = plane.axisV * plane.halfV;
            input.planes.push_back({{plane.center - u - v, plane.center + u - v,
                                     plane.center + u + v, plane.center - u + v}});
        }
    }
    if (handInput_ != nullptr)
    {
        for (int index = 0; index < 2; ++index)
        {
            const HandState& hand = handInput_->hand(index);
            SceneRay& ray = input.rays[index];
            ray.visible = hand.aimValid;
            if (!ray.visible) continue;
            ray.origin = hand.rayOrigin;
            ray.hit = hitValid_[index];
            ray.end =
                    ray.hit ? hits_[index].point : hand.rayOrigin + hand.rayDirection * kRayLength;
            ray.hitNormal = hits_[index].normal;
            ray.pinching = hand.pinching;
        }
    }
    for (const PlacedCube& cube : placed_)
        input.cubes.push_back({cube.base, Seconds(cube.placedAt)});
    return input;
}

bool XrApp::RenderContainer(XrTime displayTime, ContainerSubmission* out)
{
    XrSpatialContainerViewLocateInfoEXT viewLocateInfo{
            XR_TYPE_SPATIAL_CONTAINER_VIEW_LOCATE_INFO_EXT};
    viewLocateInfo.viewConfigurationType = viewConfigType_;
    viewLocateInfo.space = containerSpace_.get();
    viewLocateInfo.spatialContainer = container_.get();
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
            xrLocateSpatialContainerViewsEXT_(session_.get(), &locateInfo, 1, &viewState,
                                              static_cast<uint32_t>(views.size()), views.data());
    const bool canSubmit = XR_SUCCEEDED(locateResult) && viewState.shouldSubmitLayers == XR_TRUE &&
                           (viewState.viewStateFlags & kPoseValid) == kPoseValid;
    if (canSubmit != lastCanSubmit_)
    {
        LOGI("Container views: result %d, shouldSubmitLayers %d, flags 0x%llx, extent %dx%d",
             locateResult, viewState.shouldSubmitLayers,
             static_cast<unsigned long long>(viewState.viewStateFlags),
             viewState.recommendedImageExtent.width, viewState.recommendedImageExtent.height);
        lastCanSubmit_ = canSubmit;
    }
    if (!canSubmit) return false;

    // Where the world is in the container's space this frame: everything is drawn through it.
    XrSpaceLocation worldLocation{XR_TYPE_SPACE_LOCATION};
    constexpr XrSpaceLocationFlags kValid =
            XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_ORIENTATION_VALID_BIT;
    const bool worldLocated = XR_SUCCEEDED(xrLocateSpace(worldSpace_.get(), containerSpace_.get(),
                                                         displayTime, &worldLocation)) &&
                              (worldLocation.locationFlags & kValid) == kValid;
    if (worldLocated != worldLocated_)
    {
        LOGI("World space %s in the container space", worldLocated ? "located" : "not located");
        worldLocated_ = worldLocated;
    }
    if (!worldLocated) return false;

    uint32_t eyeWidth = viewState.recommendedImageExtent.width;
    uint32_t eyeHeight = viewState.recommendedImageExtent.height;
    if (eyeWidth == 0 || eyeHeight == 0)
    {
        eyeWidth = configViews_[0].recommendedImageRectWidth;
        eyeHeight = configViews_[0].recommendedImageRectHeight;
    }
    if (!target_->EnsureSwapchains(session_.get(), eyeWidth, eyeHeight)) return false;

    SceneInput input = BuildSceneInput(Seconds(displayTime));
    input.worldToContainer = Mat4::FromPose(worldLocation.pose);
    SceneDraws draws;
    BuildScene(input, &draws);

    const EyeViews eyes = BuildEyeViews(views, eyeWidth, eyeHeight);
    for (uint32_t eye = 0; eye < views.size(); ++eye)
    {
        out->views[eye].pose = views[eye].pose;
        out->views[eye].fov = views[eye].fov;
    }
    if (!target_->Render(eyes, draws, out->views)) return false;

    out->viewConfig.viewConfigurationType = viewConfigType_;
    out->projection.next = &out->viewConfig;
    out->projection.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    out->projection.space = containerSpace_.get();
    out->projection.viewCount = static_cast<uint32_t>(out->views.size());
    out->projection.views = out->views.data();
    out->layer = reinterpret_cast<const XrCompositionLayerBaseHeader*>(&out->projection);
    return true;
}

void XrApp::RenderFrame()
{
    XrFrameWaitInfo waitInfo{XR_TYPE_FRAME_WAIT_INFO};
    XrFrameState frameState{XR_TYPE_FRAME_STATE};
    if (XR_FAILED(xrWaitFrame(session_.get(), &waitInfo, &frameState))) return;
    const XrTime time = frameState.predictedDisplayTime;
    if (startTime_ == 0) startTime_ = time;

    SyncActions();
    UpdateInteraction(time);
    UpdateRenderingState();

    XrFrameBeginInfo beginInfo{XR_TYPE_FRAME_BEGIN_INFO};
    if (XR_FAILED(xrBeginFrame(session_.get(), &beginInfo))) return;

    ContainerSubmission submission;
    XrSpatialContainerLayerEXT containerLayer{XR_TYPE_SPATIAL_CONTAINER_LAYER_EXT};
    uint32_t containerLayerCount = 0;
    if (rendering_)
    {
        const bool hasLayer = RenderContainer(time, &submission);
        // No clipping: planes, rays and cubes are drawn around the user, beyond the box.
        submission.clipping.volumeClipping = XR_SPATIAL_CONTAINER_VOLUME_CLIPPING_NONE_EXT;
        containerLayer.next = &submission.clipping;
        containerLayer.spatialContainer = container_.get();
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
    endInfo.environmentBlendMode = blendMode_;
    endInfo.layerCount = 0;  // Container content is submitted through containerEndInfo.
    const XrResult result = xrEndFrame(session_.get(), &endInfo);
    if (XR_FAILED(result)) LOGE("xrEndFrame failed: %d", result);
}

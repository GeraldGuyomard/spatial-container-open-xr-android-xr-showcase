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

// Owning smart pointers for the C handles the app creates: OpenXR, EGL, Android and JNI.
// Each is a std::unique_ptr with the deleter that destroys that kind of handle. Always use the
// <Object>Ptr alias, never a bare std::unique_ptr, so a handle can't end up without its deleter.
// Pass the raw handle to C calls with .get().
//
// WebGPU objects don't need this: Dawn's C++ wrappers (wgpu::Device, wgpu::Buffer...) already
// release their reference when they go out of scope.

#include <EGL/egl.h>
#include <android/native_window.h>
#include <jni.h>
#include <openxr/openxr.h>

#include <memory>

// OpenXR handles are pointers to opaque structs on 64-bit ABIs (the only one built: arm64-v8a),
// which is what lets std::unique_ptr hold them.
static_assert(XR_PTR_SIZE == 8, "OpenXR handles must be pointers");

// --- OpenXR -------------------------------------------------------------------------------------

class XrInstanceDeleter
{
public:
    void operator()(XrInstance instance) const { xrDestroyInstance(instance); }
};
using XrInstancePtr = std::unique_ptr<XrInstance_T, XrInstanceDeleter>;

class XrSessionDeleter
{
public:
    void operator()(XrSession session) const { xrDestroySession(session); }
};
using XrSessionPtr = std::unique_ptr<XrSession_T, XrSessionDeleter>;

// Also destroys the actions created in the set.
class XrActionSetDeleter
{
public:
    void operator()(XrActionSet actionSet) const { xrDestroyActionSet(actionSet); }
};
using XrActionSetPtr = std::unique_ptr<XrActionSet_T, XrActionSetDeleter>;

class XrSpaceDeleter
{
public:
    void operator()(XrSpace space) const { xrDestroySpace(space); }
};
using XrSpacePtr = std::unique_ptr<XrSpace_T, XrSpaceDeleter>;

class XrSwapchainDeleter
{
public:
    void operator()(XrSwapchain swapchain) const { xrDestroySwapchain(swapchain); }
};
using XrSwapchainPtr = std::unique_ptr<XrSwapchain_T, XrSwapchainDeleter>;

// Extension functions, loaded at runtime: the deleter carries the pointer.
class XrSpatialContainerDeleter
{
public:
    PFN_xrDestroySpatialContainerEXT destroy = nullptr;
    void operator()(XrSpatialContainerEXT container) const
    {
        if (destroy != nullptr) destroy(container);
    }
};
using XrSpatialContainerPtr = std::unique_ptr<XrSpatialContainerEXT_T, XrSpatialContainerDeleter>;

class XrSpatialContextDeleter
{
public:
    PFN_xrDestroySpatialContextEXT destroy = nullptr;
    void operator()(XrSpatialContextEXT context) const
    {
        if (destroy != nullptr) destroy(context);
    }
};
using XrSpatialContextPtr = std::unique_ptr<XrSpatialContextEXT_T, XrSpatialContextDeleter>;

class XrSpatialSnapshotDeleter
{
public:
    PFN_xrDestroySpatialSnapshotEXT destroy = nullptr;
    void operator()(XrSpatialSnapshotEXT snapshot) const
    {
        if (destroy != nullptr) destroy(snapshot);
    }
};
using XrSpatialSnapshotPtr = std::unique_ptr<XrSpatialSnapshotEXT_T, XrSpatialSnapshotDeleter>;

class XrHandTrackerDeleter
{
public:
    PFN_xrDestroyHandTrackerEXT destroy = nullptr;
    void operator()(XrHandTrackerEXT tracker) const
    {
        if (destroy != nullptr) destroy(tracker);
    }
};
using XrHandTrackerPtr = std::unique_ptr<XrHandTrackerEXT_T, XrHandTrackerDeleter>;

class XrSceneMeshingTrackerDeleter
{
public:
    PFN_xrDestroySceneMeshingTrackerANDROID destroy = nullptr;
    void operator()(XrSceneMeshingTrackerANDROID tracker) const
    {
        if (destroy != nullptr) destroy(tracker);
    }
};
using XrSceneMeshingTrackerPtr =
        std::unique_ptr<XrSceneMeshingTrackerANDROID_T, XrSceneMeshingTrackerDeleter>;

class XrSceneMeshSnapshotDeleter
{
public:
    PFN_xrDestroySceneMeshSnapshotANDROID destroy = nullptr;
    void operator()(XrSceneMeshSnapshotANDROID snapshot) const
    {
        if (destroy != nullptr) destroy(snapshot);
    }
};
using XrSceneMeshSnapshotPtr =
        std::unique_ptr<XrSceneMeshSnapshotANDROID_T, XrSceneMeshSnapshotDeleter>;

// --- EGL ----------------------------------------------------------------------------------------
// EGL handles are void pointers. Contexts and surfaces need their display to be destroyed, so
// declare an EglDisplayPtr before them: it is then destroyed after them.

class EglDisplayDeleter
{
public:
    void operator()(EGLDisplay display) const
    {
        eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglTerminate(display);
    }
};
using EglDisplayPtr = std::unique_ptr<void, EglDisplayDeleter>;

class EglContextDeleter
{
public:
    EGLDisplay display = EGL_NO_DISPLAY;
    void operator()(EGLContext context) const { eglDestroyContext(display, context); }
};
using EglContextPtr = std::unique_ptr<void, EglContextDeleter>;

class EglSurfaceDeleter
{
public:
    EGLDisplay display = EGL_NO_DISPLAY;
    void operator()(EGLSurface surface) const { eglDestroySurface(display, surface); }
};
using EglSurfacePtr = std::unique_ptr<void, EglSurfaceDeleter>;

// --- Android and JNI
// ------------------------------------------------------------------------------

class ANativeWindowDeleter
{
public:
    void operator()(ANativeWindow* window) const { ANativeWindow_release(window); }
};
using ANativeWindowPtr = std::unique_ptr<ANativeWindow, ANativeWindowDeleter>;

// Deletes a JNI global reference. It must be destroyed on a thread attached to the JVM.
class GlobalRefDeleter
{
public:
    JavaVM* vm = nullptr;
    void operator()(jobject ref) const
    {
        JNIEnv* env = nullptr;
        if (vm != nullptr && vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK)
        {
            env->DeleteGlobalRef(ref);
        }
    }
};
using GlobalRefPtr = std::unique_ptr<_jobject, GlobalRefDeleter>;

// The JNIEnv of a native thread attached with AttachCurrentThread; destroying it detaches the
// thread. It must be destroyed on that same thread.
class JniDetachDeleter
{
public:
    JavaVM* vm = nullptr;
    void operator()(JNIEnv*) const { vm->DetachCurrentThread(); }
};
using AttachedJniEnvPtr = std::unique_ptr<JNIEnv, JniDetachDeleter>;

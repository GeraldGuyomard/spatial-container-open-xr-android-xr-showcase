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

// Spatial Container demo: a self-rendering OpenXR spatial container whose content is drawn with
// WebGPU (Dawn), driven from a Kotlin activity that also shows a Compose XR SpatialPanel. The
// OpenXR frame loop runs on its own thread. It outlines the horizontal planes found in the room,
// draws a ray from each pointing hand, places a rotating cube wherever the user pinches on a
// plane, and shows the environment mesh the runtime reconstructs.

#include <jni.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

#include "handle_ptr.h"
#include "log.h"
#include "xr_app.h"

namespace
{

JavaVM* gVm = nullptr;
GlobalRefPtr gActivity;
std::thread gThread;
std::atomic<bool> gStop{false};
std::mutex gLifecycleMutex;  // Serializes start and stop.
std::mutex gAppMutex;
XrApp* gApp = nullptr;  // Guarded by gAppMutex; owned by the render thread.

void renderLoop()
{
    XrApp xrApp(gVm, gActivity.get());
    if (!xrApp.initialize())
    {
        LOGE("Initialization failed");
        return;
    }
    {
        std::lock_guard<std::mutex> lock(gAppMutex);
        gApp = &xrApp;
    }
    bool exitRequested = false;
    while (!gStop && !exitRequested)
    {
        xrApp.pollEvents(&exitRequested);
        if (xrApp.isSessionRunning())
        {
            xrApp.renderFrame();
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
    std::lock_guard<std::mutex> lock(gAppMutex);
    gApp = nullptr;
    // xrApp is destroyed here, on the thread that created it.
}

void stopLoop()
{
    gStop = true;
    if (gThread.joinable()) gThread.join();
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeStart(JNIEnv* env, jobject,
                                                                       jobject activity)
{
    std::lock_guard<std::mutex> lock(gLifecycleMutex);
    if (gThread.joinable()) return;
    env->GetJavaVM(&gVm);
    gActivity = GlobalRefPtr(env->NewGlobalRef(activity), GlobalRefDeleter{gVm});
    gStop = false;
    gThread = std::thread(renderLoop);
}

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeStop(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gLifecycleMutex);
    stopLoop();
    gActivity.reset();
}

extern "C" JNIEXPORT jint JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetHorizontalPlaneCount(JNIEnv*,
                                                                                         jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    return gApp != nullptr ? gApp->horizontalPlaneCount() : 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetVerticalPlaneCount(JNIEnv*,
                                                                                       jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    return gApp != nullptr ? gApp->verticalPlaneCount() : 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetPlacedCount(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    return gApp != nullptr ? gApp->placedCount() : 0;
}

extern "C" JNIEXPORT jfloat JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetSuggestedContainerWidth(JNIEnv*,
                                                                                            jobject)
{
    return XrApp::suggestedContainerWidth();
}

extern "C" JNIEXPORT jboolean JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeIsInteractable(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    return gApp != nullptr && gApp->isInteractable() ? JNI_TRUE : JNI_FALSE;
}

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeRequestImmersive(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    if (gApp != nullptr) gApp->requestImmersive();
}

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeClearPlaced(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    if (gApp != nullptr) gApp->requestClear();
}

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeSetMeshVisible(JNIEnv*, jobject,
                                                                                jboolean visible)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    if (gApp != nullptr) gApp->setMeshVisible(visible == JNI_TRUE);
}

// One line for the panel: the scene mesh's state and figures, or empty while it's unavailable.
extern "C" JNIEXPORT jstring JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetMeshSummary(JNIEnv* env,
                                                                                jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    if (gApp == nullptr || !gApp->hasMesh()) return env->NewStringUTF("");
    const SceneMeshStats stats = gApp->meshStats();
    std::array<char, 256> text{};
    if (stats.generation == 0)
    {
        std::snprintf(text.data(), text.size(), "Mesh: waiting for data (%s)",
                      stats.state == XR_SCENE_MESH_TRACKING_STATE_TRACKING_ANDROID
                              ? "tracking"
                              : "not tracking");
    }
    else
    {
        std::snprintf(text.data(), text.size(),
                      "Mesh: %u submeshes · %u triangles · edge ~%.1f cm (%.1f–%.1f) · plane fit "
                      "±%.1f mm (max %.1f)",
                      stats.submeshes, stats.triangles, stats.edgeMedian * 100.0f,
                      stats.edgeP10 * 100.0f, stats.edgeP90 * 100.0f, stats.planeFitRms * 1000.0f,
                      stats.planeFitMax * 1000.0f);
    }
    return env->NewStringUTF(text.data());
}

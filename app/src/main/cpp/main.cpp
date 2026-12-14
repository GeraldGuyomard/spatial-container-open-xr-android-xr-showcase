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
// draws a ray from each pointing hand, and places a rotating cube wherever the user pinches on a
// plane.

#include <jni.h>

#include <atomic>
#include <chrono>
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

void RenderLoop()
{
    XrApp xrApp(gVm, gActivity.get());
    if (!xrApp.Initialize())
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
        xrApp.PollEvents(&exitRequested);
        if (xrApp.IsSessionRunning())
        {
            xrApp.RenderFrame();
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

void StopLoop()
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
    gThread = std::thread(RenderLoop);
}

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeStop(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gLifecycleMutex);
    StopLoop();
    gActivity.reset();
}

extern "C" JNIEXPORT jint JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetPlaneCount(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    return gApp != nullptr ? gApp->PlaneCount() : 0;
}

extern "C" JNIEXPORT jint JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeGetPlacedCount(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    return gApp != nullptr ? gApp->PlacedCount() : 0;
}

extern "C" JNIEXPORT void JNICALL
Java_com_geraldguyomard_spatialcontainer_ContainerRenderer_nativeClearPlaced(JNIEnv*, jobject)
{
    std::lock_guard<std::mutex> lock(gAppMutex);
    if (gApp != nullptr) gApp->RequestClear();
}

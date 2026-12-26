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

package com.geraldguyomard.spatialcontainer

import android.app.Activity
import android.util.Log

/** Log tag shared with the native code (log.h): `adb logcat -s SCDemo`. */
const val LogTag = "SCDemo"

/**
 * The native OpenXR spatial container, rendered with WebGPU (Dawn): horizontal planes, hand rays
 * and the cubes placed with a pinch. It runs its own frame loop on a native thread, next to the
 * activity's Compose XR UI.
 */
object ContainerRenderer {
    init {
        System.loadLibrary("spatialcontainer")
    }

    /** Starts the container's OpenXR session and frame loop. */
    fun start(activity: Activity) {
        Log.i(LogTag, "Starting container renderer from ${activity.javaClass.simpleName}")
        nativeStart(activity)
    }

    /** Stops the frame loop and tears down the OpenXR session. */
    fun stop() {
        Log.i(LogTag, "Stopping container renderer")
        nativeStop()
    }

    /** Number of horizontal planes currently detected. */
    fun horizontalPlaneCount(): Int = nativeGetHorizontalPlaneCount()

    /** Number of vertical planes currently detected. */
    fun verticalPlaneCount(): Int = nativeGetVerticalPlaneCount()

    /** Number of cubes placed with a pinch. */
    fun placedCount(): Int = nativeGetPlacedCount()

    /** The container's width as the app asks for it, in meters (the runtime may adjust it). */
    fun suggestedContainerWidth(): Float = nativeGetSuggestedContainerWidth()

    /** Whether the system currently lets the container receive input (its focus). */
    fun isInteractable(): Boolean = nativeIsInteractable()

    /**
     * Switches the container to immersive mode: no bounds, no system handle, no Compose panels.
     * Leave it with the red button above the left palm (pinch it with the right hand).
     */
    fun requestImmersive() {
        Log.i(LogTag, "Go immersive button pressed")
        nativeRequestImmersive()
    }

    /** Shows or hides the scene mesh wireframe. */
    fun setMeshVisible(visible: Boolean) = nativeSetMeshVisible(visible)

    /** One line about the scene mesh (state and figures), or empty while it's unavailable. */
    fun meshSummary(): String = nativeGetMeshSummary()

    /** Removes every placed cube. */
    fun clearPlaced() {
        Log.i(LogTag, "Clear button pressed")
        nativeClearPlaced()
    }

    private external fun nativeStart(activity: Activity)
    private external fun nativeStop()
    private external fun nativeGetHorizontalPlaneCount(): Int
    private external fun nativeGetVerticalPlaneCount(): Int
    private external fun nativeGetPlacedCount(): Int
    private external fun nativeIsInteractable(): Boolean
    private external fun nativeGetSuggestedContainerWidth(): Float
    private external fun nativeRequestImmersive()
    private external fun nativeClearPlaced()
    private external fun nativeSetMeshVisible(visible: Boolean)
    private external fun nativeGetMeshSummary(): String
}

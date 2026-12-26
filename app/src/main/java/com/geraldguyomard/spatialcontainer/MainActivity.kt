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

import android.content.Intent
import android.content.pm.PackageManager
import android.os.Bundle
import android.util.Log
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.Button
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.unit.dp
import androidx.xr.compose.platform.LocalSession
import androidx.xr.compose.spatial.Subspace
import androidx.xr.compose.subspace.SpatialActivityPanel
import androidx.xr.compose.subspace.SpatialPanel
import androidx.xr.compose.subspace.rememberSpatialActivityPanelController
import androidx.xr.compose.subspace.layout.SubspaceModifier
import androidx.xr.compose.subspace.layout.height
import androidx.xr.compose.subspace.layout.movable
import androidx.xr.compose.subspace.layout.offset
import androidx.xr.compose.subspace.layout.resizable
import androidx.xr.compose.subspace.layout.width
import androidx.xr.scenecore.scene
import kotlinx.coroutines.delay

// Android XR permissions, as strings: not every compile SDK has them in android.Manifest.
private const val HandTracking = "android.permission.HAND_TRACKING"
private const val SceneUnderstanding = "android.permission.SCENE_UNDERSTANDING_COARSE"
private const val SceneUnderstandingFine = "android.permission.SCENE_UNDERSTANDING_FINE"

// The control panel's size, and the gap between it and the container's left side, in meters.
private val PanelWidth = 520.dp
private val PanelHeight = 600.dp
private const val PanelGapMeters = 0.1f

/** Which features the user allowed; null until both permission requests are answered. */
private data class Permissions(val hands: Boolean, val planes: Boolean, val mesh: Boolean)

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Log.i(LogTag, "MainActivity created")
        setContent {
            MaterialTheme {
                var permissions by remember { mutableStateOf(grantedPermissions()) }
                val launcher = rememberLauncherForActivityResult(
                    ActivityResultContracts.RequestMultiplePermissions()
                ) { results ->
                    Log.i(LogTag, "Permission results: $results")
                    permissions = Permissions(
                        hands = results[HandTracking] ?: isGranted(HandTracking),
                        planes = results[SceneUnderstanding] ?: isGranted(SceneUnderstanding),
                        mesh = results[SceneUnderstandingFine] ?: isGranted(SceneUnderstandingFine),
                    )
                }
                LaunchedEffect(Unit) {
                    if (permissions == null) {
                        launcher.launch(arrayOf(HandTracking, SceneUnderstanding, SceneUnderstandingFine))
                    }
                }
                Subspace {
                    // The container and this panel both start centered at eye level: start the
                    // panel just outside the container's left side. Dp and meters convert through
                    // pixels, with Compose's density and SceneCore's pixel density.
                    val pixelDensity = checkNotNull(LocalSession.current).scene.virtualPixelDensity
                    val density = LocalDensity.current
                    val panelWidthMeters =
                        pixelDensity.convertPixelsToMeters(with(density) { PanelWidth.toPx() })
                    val offsetMeters = ContainerRenderer.suggestedContainerWidth() / 2 +
                        PanelGapMeters + panelWidthMeters / 2
                    val panelOffset = with(density) {
                        pixelDensity.convertMetersToPixels(offsetMeters).toDp()
                    }
                    LaunchedEffect(offsetMeters) {
                        Log.i(
                            LogTag,
                            "Panel starts %.2f m left of center (panel %.2f m wide)".format(
                                offsetMeters, panelWidthMeters
                            ),
                        )
                    }
                    SpatialPanel(
                        SubspaceModifier.offset(x = -panelOffset).width(PanelWidth)
                            .height(PanelHeight).movable().resizable()
                    ) {
                        ControlPanel(permissions)
                    }
                    // The OpenXR container runs in its own activity so this one stays a plain
                    // Compose XR activity (an activity that renders with OpenXR loses its panels).
                    // The hosted activity's own 2D window is only a gray placeholder: the container
                    // is drawn separately by OpenXR. Keep its panel tiny so it is effectively hidden.
                    // It starts once the permissions are answered, so OpenXR sees the final grants.
                    if (permissions != null) {
                        val controller = rememberSpatialActivityPanelController(
                            Intent(this@MainActivity, ContainerActivity::class.java)
                        )
                        SpatialActivityPanel(controller, SubspaceModifier.width(1.dp).height(1.dp))
                    }
                }
            }
        }
    }

    private fun isGranted(permission: String): Boolean =
        checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED

    /** The current grants if all are already given, else null (they need asking). */
    private fun grantedPermissions(): Permissions? =
        if (isGranted(HandTracking) && isGranted(SceneUnderstanding) &&
            isGranted(SceneUnderstandingFine)
        ) {
            Permissions(hands = true, planes = true, mesh = true)
        } else {
            null
        }
}

@Composable
private fun ControlPanel(permissions: Permissions?) {
    var horizontalPlanes by remember { mutableIntStateOf(0) }
    var verticalPlanes by remember { mutableIntStateOf(0) }
    var placed by remember { mutableIntStateOf(0) }
    var interactable by remember { mutableStateOf(false) }
    var meshSummary by remember { mutableStateOf("") }
    var showMesh by remember { mutableStateOf(true) }
    // The counts are owned by the native container; poll them.
    LaunchedEffect(Unit) {
        while (true) {
            horizontalPlanes = ContainerRenderer.horizontalPlaneCount()
            verticalPlanes = ContainerRenderer.verticalPlaneCount()
            placed = ContainerRenderer.placedCount()
            interactable = ContainerRenderer.isInteractable()
            meshSummary = ContainerRenderer.meshSummary()
            delay(200)
        }
    }
    Surface(modifier = Modifier.fillMaxSize()) {
        Column(
            modifier = Modifier.padding(24.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            Text("Spatial Container showcase", style = MaterialTheme.typography.headlineSmall)
            when {
                permissions == null -> Text("Waiting for the hand tracking and scene permissions…")
                else -> {
                    Text("Look around to find floors, tables and walls, then point at a table or the floor and pinch to place a cube.")
                    if (!permissions.planes) Text("Scene permission denied: planes are off.")
                    if (!permissions.hands) Text("Hand tracking permission denied: pinch is off.")
                    if (!permissions.mesh) Text("Fine scene permission denied: the mesh is off.")
                    Text("Planes: $horizontalPlanes horizontal (cyan) · $verticalPlanes vertical (magenta)")
                    Text("Placed: $placed")
                    Text(
                        if (interactable) "Container: focused"
                        else "Container: being moved — pinch outside it to finish"
                    )
                    if (meshSummary.isNotEmpty()) {
                        Row(
                            horizontalArrangement = Arrangement.spacedBy(12.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Switch(
                                checked = showMesh,
                                onCheckedChange = {
                                    showMesh = it
                                    ContainerRenderer.setMeshVisible(it)
                                },
                            )
                            Text("Show mesh (lime)")
                        }
                        Text(meshSummary, style = MaterialTheme.typography.bodySmall)
                    }
                    Row(horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                        Button(onClick = { ContainerRenderer.requestImmersive() }) {
                            Text("Go immersive")
                        }
                        Button(onClick = { ContainerRenderer.clearPlaced() }, enabled = placed > 0) {
                            Text("Clear")
                        }
                    }
                    Text(
                        "To come back from immersive: turn your left palm toward you, point at " +
                            "the red button above it with your right hand and pinch.",
                        style = MaterialTheme.typography.bodySmall,
                    )
                }
            }
        }
    }
}

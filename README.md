# OpenXR Spatial Container on Android XR — showcase

A native Android XR sample that renders 3D content inside an **OpenXR spatial container**
(`XR_EXT_spatial_container`) next to **Jetpack Compose for XR** panels. It renders with **WebGPU**
through [Dawn](https://dawn.googlesource.com/dawn), into an Android surface swapchain, and uses
OpenXR scene understanding and hand tracking.

## What it does

- **Planes.** Look around: the floors, tables and walls the device detects
  (`XR_EXT_spatial_plane_tracking`) are drawn as wireframe rectangles, **cyan for horizontal
  planes** and **magenta for vertical ones**. Planes the runtime has merged into another are left
  out (`XR_ANDROID_spatial_component_subsumed_by`).
- **Pointing.** Each tracked hand casts a ray from the system aim pose (`XR_EXT_hand_interaction`).
  The ray stops on the first plane it hits, where a yellow ring marks the point.
- **Scene mesh.** The environment mesh the runtime reconstructs (`XR_ANDROID_scene_meshing`) is
  drawn as a **lime** wireframe, refreshed twice a second as you look around. Only submeshes that
  are new or have a newer `lastUpdatedTime` are fetched again. The panel shows its size and two
  figures to judge it: the edge length (how coarse it is) and the distance of the mesh to the
  detected planes (how precise it is). A **Show mesh** switch hides it. It needs the
  `SCENE_UNDERSTANDING_FINE` permission, requested at startup with the others.
- **Pinch to place.** Touch your thumb and index fingertips (`XR_EXT_hand_tracking` joints) while
  pointing at a horizontal plane: a rotating cube in a wireframe box appears there. Up to 32 are
  kept; the panel's **Clear** button removes them.
- **Compose XR panel.** Shows the plane and cube counts and the mesh figures, with **Go immersive** and **Clear**
  buttons.
- **Immersive mode.** **Go immersive** switches the container to immersive mode: no bounds and no
  system handle. Compose panels aren't shown there, so the way back is hands only: turn your
  **left palm toward you**, point your **right hand** at the red square with a cross above it, and
  pinch. The container returns to bounded mode and the panel comes back.

Everything is drawn in a fixed world space (a `LOCAL` reference space) and located in the
container's space each frame, so moving the container doesn't move the planes or the cubes. Volume
clipping is off, so content shows beyond the container's box.

Compose XR panels and the container occlude each other correctly by depth on the XREAL Aura, the
test device: a panel in front of the container hides the content behind it.

## Limitations of bounded containers

Two limitations of bounded mode, seen on the XREAL Aura, are why the app offers immersive mode:

- **The app can't position the container.** `XrSpatialContainerCreateInfoEXT` only takes a
  suggested size (`suggestedBounds`), with no pose, and no OpenXR call moves the container
  afterwards: the system places it and only the user can move it. On the Aura it appears with its
  bottom at eye level, so planes below your line of sight stay hidden until you drag the container
  down by its handle.
- **The system handles collide with the app's own gestures.** A bounded container comes with
  system handles to move and resize it, and no OpenXR call turns them off. Where the container
  overlaps the area you point at, the system takes the pinch for its handles: the app's ray and hit
  marker don't show and pinch-to-place doesn't work until the container is moved aside.
- **Focus belongs to the system.** Only the runtime decides whether the container is
  interactable. On the Aura, pinching the container's white base or one of its edges starts moving
  the container: it stops being interactable as soon as the fingers close. A pinch anywhere outside
  the container ends the move, and the container is interactable again about 0.6 to 0.9 s after
  that pinch is released. The system picks its target without seeing the app's content (the
  surface swapchain carries no depth), so a pinch aimed at a table can go through it and grab the
  container's base behind it. The app's ray and pinch therefore only act while the container is
  interactable (and always in immersive mode); the panel shows which state it's in, and each pinch
  is logged with the container's state ("Pinch trace").

Immersive mode has neither problem: it has no bounds and no handles, and content shows all around
you.

## Requirements

- An Android XR device that supports `XR_EXT_spatial_container`. It was tested on the XREAL Aura.
- Android Studio with the NDK and CMake 3.31.6.
- Git and Python 3. The first native build clones Dawn (`chromium/7999`) and the few third-party
  libraries it needs into `app/third_party/`, about 210 MB on disk. The clone is shallow and sparse: it skips Dawn's test data and anything else the build doesn't read, and Dawn's tests,
  benchmarks, fuzzers and tools are not built. Later builds reuse that checkout. A checkout made
  by an older version of this project is reused as is; delete `app/third_party/dawn` to get the
  smaller one.

## Build and run

```bash
./gradlew :app:installDebug
```

Then follow the logs:

```bash
adb logcat -s SCDemo
```

## How it works

```
MainActivity (Compose XR, Full Space Managed)
 ├─ SpatialPanel            → ControlPanel: counts, Go immersive, Clear
 └─ SpatialActivityPanel    → ContainerActivity (1×1 dp, hidden)
                                └─ native render thread: XrApp + Renderer
```

- **Two activities.** On Android XR, when an activity renders through OpenXR, its 2D window is
  replaced by a gray placeholder, along with its Compose panels. So `MainActivity` stays a plain
  Compose XR activity. It hosts `ContainerActivity` in a `SpatialActivityPanel`, and that activity
  runs the OpenXR container. `MainActivity` asks for the hand tracking and scene understanding
  permissions first, so OpenXR starts with the final grants.
- **`XrApp`** ([`xr_app.cpp`](app/src/main/cpp/xr_app.cpp)) owns the OpenXR instance, session,
  container, input actions and frame loop. The session is never begun: frames follow
  `XR_EXT_spatial_container_self_rendering` and `shouldSubmitLayers`. It also places the cubes,
  requests bounds-mode changes and handles the palm exit button.
- **`PlaneTracker`** ([`plane_tracker.cpp`](app/src/main/cpp/plane_tracker.cpp)) runs
  `XR_EXT_spatial_entity` discovery snapshots for planes and raycasts against them.
- **`SceneMeshTracker`** ([`scene_mesh.cpp`](app/src/main/cpp/scene_mesh.cpp)) runs on its own
  thread. Twice a second it snapshots the scene mesh around the head, fetches only the submeshes
  that are new or updated (a cache keyed by UUID), builds each one's wireframe (unique triangle
  edges) once, and publishes the result with a generation number. The render thread never waits
  for it.
- **`MeshArena`** ([`mesh_arena.cpp`](app/src/main/cpp/mesh_arena.cpp)) keeps the whole mesh in
  one vertex and one index buffer, so it's a single draw call per eye. Each submesh has its own
  range with room to grow; a new generation only rewrites the submeshes that changed, with at
  most 1 ms of uploads per frame. It's built on **`GrowableBuffer`**
  ([`growable_buffer.h`](app/src/main/cpp/growable_buffer.h)), a reusable WebGPU buffer that
  grows on demand, and its `RangeAllocator`.
- **`HandInput`** ([`hand_input.cpp`](app/src/main/cpp/hand_input.cpp)) locates the aim rays and
  hand joints, and detects the pinch from the gap between the fingertip surfaces (joint distance
  minus joint radii).
- **`Renderer`** and **`RenderTarget`** ([`renderer.h`](app/src/main/cpp/renderer.h),
  [`renderer.cpp`](app/src/main/cpp/renderer.cpp)) render with WebGPU through Dawn, which runs on
  Vulkan. `Renderer` owns the device, the pipelines and the shared geometry; the container's
  `RenderTarget` has its own `XR_KHR_android_surface_swapchain` that Dawn presents to. OpenXR
  needs a GL ES binding to create the session, so a small EGL pbuffer context supplies it and never
  draws.
- **Shaders.** [`shaders/scene.wgsl`](app/src/main/cpp/shaders/scene.wgsl) includes
  [`shader_types.h`](app/src/main/cpp/shader_types.h), which declares the uniform struct once for
  both WGSL and C++. The build runs the shader through the C preprocessor and embeds the result.
- **Scene** ([`scene.cpp`](app/src/main/cpp/scene.cpp)): geometry, animation, eye matrices and
  uniform packing, independent of the GPU.
- **Ownership.** Dawn's C++ objects (`wgpu::Device`, `wgpu::Buffer`, …) are reference-counted
  and release themselves. OpenXR, EGL, Android and JNI handles are held in `std::unique_ptr`
  aliases with the matching deleter (`XrSessionPtr`, `XrSpacePtr`, `EglContextPtr`, …, in
  [`handle_ptr.h`](app/src/main/cpp/handle_ptr.h)), so nothing is destroyed by hand. Teardown
  order follows the order members are declared in.

## Coding conventions

These apply to the native code in `app/src/main/cpp`.

**Formatting.** `.clang-format` at the repository root holds the style. Apply it with the
`clang-format` that ships with the Android NDK:

```bash
"$ANDROID_HOME/ndk/<version>/toolchains/llvm/prebuilt/<host>/bin/clang-format" -i app/src/main/cpp/*.h app/src/main/cpp/*.cpp
```

- **Braces are aligned (Allman style).** An opening brace goes on its own line, in the same column
  as its closing brace: functions, classes, control statements, lambdas and namespaces. A body
  that fits on one line keeps both braces on that line, for short accessors in a class.
- 4-space indents, 100-column lines.

**Naming.** camelCase everywhere:

- functions and methods start lowercase: `initialize()`, `renderFrame()`, `buildScene()`;
- private and protected members, data and functions alike, start with `_`: `_sessionState`,
  `_planeTracker`, `_xrPollFutureEXT`, `_pollFuture()`, `_createSession()`;
- public members, parameters and locals have no prefix: `plane.center`, `eyeWidth`;
- types start uppercase (`XrApp`, `PlaneHit`), constants with `k` (`kMaxDraws`), globals with `g`
  (`gApp`).

**Conditions.** Only a `bool` is tested directly (`if (_visible)`, `if (!canSubmit)`). Everything
else is compared explicitly:

- pointers and smart pointers with `nullptr`: `if (_container == nullptr)`, not `if (!_container)`;
- OpenXR handles with `XR_NULL_HANDLE`, and `XrBool32` with `XR_TRUE` or `XR_FALSE`;
- `EGLBoolean` results with `EGL_FALSE`;
- integers and bit masks with a number: `(flags & bit) != 0`.

**C++, not C.**

- Use `std::array` instead of C arrays, `std::span` and `std::string_view` for views, and plain
  assignment instead of `memcpy` or `strcpy`. C-style code stays only at the boundary with a C API
  (OpenXR, EGL, JNI) or a raw byte buffer, converted there (`.data()`, `copyName`).
- Prefer the `class` keyword over `struct`, plain data included: `class Plane { public: ... };`.
  `struct` stays only where another language needs it (the WGSL side of `shader_types.h`).
- Never leave a member uninitialized: give every member a default initializer (`{}`, `= 0`,
  `= nullptr`, `= Mat4::identity()`, ...).
- Owned C handles go in the `<Object>Ptr` aliases of `handle_ptr.h`, never a bare
  `std::unique_ptr`.
- Structs shared with WGSL shaders are declared once, in `shader_types.h`.

## License

Apache 2.0. See [LICENSE](LICENSE).

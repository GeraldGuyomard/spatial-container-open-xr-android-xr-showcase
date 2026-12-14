# OpenXR Spatial Container on Android XR — showcase

A native Android XR sample that renders 3D content inside an **OpenXR spatial container**
(`XR_EXT_spatial_container`) next to **Jetpack Compose for XR** panels. It renders with **WebGPU**
through [Dawn](https://dawn.googlesource.com/dawn), into an Android surface swapchain.

The scene is a rotating cube and the container's bounds as a wireframe. A white cube switches the
container between **bounded** and **immersive** mode when you point at it and pinch. A Compose XR
panel shows the current mode and has a button to switch it.

![The OpenXR spatial container (rotating cube, bounds wireframe, white toggle cube) next to the Compose XR control panel](docs/images/side-by-side.webp)

*The OpenXR spatial container in bounded mode, next to the Compose XR control panel, on an XREAL
Aura. (This screenshot predates the second container.)*

### Two containers

The app opens **two spatial containers with the same scene**, from one OpenXR session. This tests
whether the compositor orders two containers correctly when they overlap on screen. Each one has an
accent colour on its bounds wireframe and its toggle cube: **cyan for container 1**, **magenta for
container 2**. Both are created by the same code with their own state and swapchains
(`XrApp::Container` and `RenderTarget`), and they're submitted together in one `xrEndFrame`.
OpenXR can't choose where a container appears, so drag them by their handles until they overlap.
Each toggle cube switches only its own container. The panel's mode button acts on container 1.
Logs are prefixed `[C1]` and `[C2]`.

Results on the XREAL Aura:

- **Containers are ordered correctly against each other.** When two bounded containers overlap,
  the one closer to the viewer hides the one behind it.
- **Only one container is shown in immersive mode.** When a container switches to immersive, the
  other one stops being rendered.

## Requirements

- An Android XR device that supports `XR_EXT_spatial_container`. It was tested on the XREAL Aura.
- Android Studio with the NDK and CMake 3.31.6.
- Git and Python 3. The first native build clones Dawn (`chromium/7999`) and the few third-party
  libraries it needs into `app/third_party/`, about 210 MB on disk (down from about 700 MB). The clone is shallow and
  sparse: it skips Dawn's test data and anything else the build doesn't read, and Dawn's tests,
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
 ├─ SpatialPanel            → ControlPanel: bounds mode toggle
 └─ SpatialActivityPanel    → ContainerActivity (1×1 dp, hidden)
                                └─ native render thread: XrApp + Renderer
```

- **Two activities.** On Android XR, when an activity renders through OpenXR, its 2D window is
  replaced by a gray placeholder, along with its Compose panels. So `MainActivity` stays a plain
  Compose XR activity. It hosts `ContainerActivity` in a `SpatialActivityPanel`, and that activity
  runs the OpenXR container.
- **`XrApp`** ([`xr_app.cpp`](app/src/main/cpp/xr_app.cpp)) owns the OpenXR instance, session,
  containers, input actions and frame loop. The session is never begun: frames follow
  `XR_EXT_spatial_container_self_rendering` and `shouldSubmitLayers`.
- **`Renderer`** and **`RenderTarget`** ([`renderer.h`](app/src/main/cpp/renderer.h),
  [`renderer.cpp`](app/src/main/cpp/renderer.cpp)) render with WebGPU through Dawn, which runs on
  Vulkan. `Renderer` owns the device, the pipelines and the shared geometry; each container gets a
  `RenderTarget` with its own `XR_KHR_android_surface_swapchain` that Dawn presents to. OpenXR
  needs a GL ES binding to create the session, so a small EGL pbuffer context supplies it and never
  draws. Surface swapchains only carry colour, so no layer depth is submitted. The WGSL shaders are
  in `renderer.cpp`.
- **Scene** ([`scene.cpp`](app/src/main/cpp/scene.cpp)): geometry, animation, eye matrices and
  uniform packing, independent of the GPU.
- **Ownership.** Dawn's C++ objects (`wgpu::Device`, `wgpu::Buffer`, …) are reference-counted
  and release themselves. OpenXR, EGL, Android and JNI handles are held in `std::unique_ptr`
  aliases with the matching deleter (`XrSessionPtr`, `XrSpacePtr`, `EglContextPtr`, …, in
  [`handle_ptr.h`](app/src/main/cpp/handle_ptr.h)), so nothing is destroyed by hand. Teardown
  order follows the order members are declared in.

## Occlusion with Compose XR panels (fixed by a firmware update)

On earlier XREAL Aura firmware, the compositor drew the spatial container **over** Compose XR panels
whatever their distance, even though two containers were ordered correctly against each other.
**After a firmware update, depth occlusion is respected:** a Compose XR panel in front of the
container now hides the container's content behind it. The app needed no change.

![Earlier firmware: the Compose XR panel is closer to the viewer than the container, yet the cube, the toggle cube and the bounds wireframe are drawn over it](docs/images/occlusion-limitation.webp)

*Earlier firmware: the Compose XR panel is in front of the container, closer to the viewer, yet the
cube, the white toggle cube and the wireframe were drawn over it, covering its "Switch to Vulkan"
button (the app could switch between WebGPU and Vulkan then).*

At the time, we checked that our depth submission wasn't at fault. The overdraw happened with
both backends:

| Backend | Swapchains | Layer depth (`XR_KHR_composition_layer_depth`) |
|---|---|---|
| WebGPU (Dawn) | Android surface swapchain, colour only | not submitted |
| Vulkan | runtime-owned colour (`R8G8B8A8_UNORM`) and depth (`D32_SFLOAT`) | submitted on every frame (near 0.05 m, far 100 m) |

The table is kept as a record; the Vulkan backend has since been removed. If you're on older firmware and see the overdraw, update the
device, or place Compose XR panels beside the container rather than in front of it.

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
  `= nullptr`, `= Mat4::Identity()`, ...).
- Owned C handles go in the `<Object>Ptr` aliases of `handle_ptr.h`, never a bare
  `std::unique_ptr`.
- Structs shared with WGSL shaders are declared once, in `shader_types.h`.

## License

Apache 2.0. See [LICENSE](LICENSE).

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

// The renderer: WebGPU through Dawn. Dawn creates its own Vulkan device and can't render into
// OpenXR swapchain images, so colour goes through XR_KHR_android_surface_swapchain (an Android
// Surface that Dawn presents to). OpenXR still requires a graphics binding to create the session:
// a 1x1 pbuffer EGL context exists for that only and never draws. Surface swapchains carry no
// depth, so no layer depth is submitted.
//
// XrApp owns the OpenXR instance, session and containers. Renderer owns the GPU device, the
// graphics binding, the pipelines and the shared geometry, and creates one RenderTarget per
// container.
//
// Call order: initialize -> sessionBinding -> (xrCreateSession) -> createTarget per container ->
// per frame and container: ensureSwapchains + render. Targets are destroyed before the session,
// and the Renderer after it.

#include <EGL/egl.h>
#include <jni.h>
#include <openxr/openxr.h>
#include <openxr/openxr_platform.h>
#include <webgpu/webgpu_cpp.h>

#include <array>
#include <cstdint>
#include <memory>

#include "handle_ptr.h"
#include "scene.h"

class RenderTarget;

class Renderer
{
public:
    explicit Renderer(JavaVM* vm) : _vm(vm) {}
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Creates the EGL context for the session binding and the WebGPU device.
    bool initialize(XrInstance instance, XrSystemId systemId);

    // Graphics binding structure to chain into XrSessionCreateInfo (valid after initialize).
    const void* sessionBinding() const { return &_binding; }

    // Resources for one more container (valid after initialize).
    std::unique_ptr<RenderTarget> createTarget();

private:
    friend class RenderTarget;

    bool _createEglContext();
    bool _initializeDawn();
    // (Re)creates the pipelines when a surface reports another format.
    void _ensurePipelines(wgpu::TextureFormat format);

    JavaVM* _vm = nullptr;
    PFN_xrCreateSwapchainAndroidSurfaceKHR _xrCreateSwapchainAndroidSurfaceKHR = nullptr;

    // Members are destroyed in reverse order: the Dawn objects (last created first), then EGL.

    // EGL context used only to satisfy the session graphics binding.
    EglDisplayPtr _eglDisplay;
    EglContextPtr _eglContext;
    EglSurfacePtr _eglSurface;
    EGLConfig _eglConfig = nullptr;
    XrGraphicsBindingOpenGLESAndroidKHR _binding{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};

    wgpu::Instance _instance;
    wgpu::Adapter _adapter;
    wgpu::Device _device;
    wgpu::Queue _queue;
    wgpu::BindGroupLayout _bindGroupLayout;
    wgpu::Buffer _cubeVertexBuffer;
    wgpu::Buffer _cubeIndexBuffer;
    uint32_t _cubeIndexCount = 0;
    wgpu::TextureFormat _surfaceFormat = wgpu::TextureFormat::Undefined;
    wgpu::RenderPipeline _litPipeline;
    wgpu::RenderPipeline _linePipeline;
};

// The surface swapchain, depth texture, uniforms and line vertices of one container. Every
// container submits its own layer in the same frame, so containers can't share swapchains. The
// device, pipelines and geometry come from the Renderer, which outlives every target.
class RenderTarget
{
public:
    explicit RenderTarget(Renderer& renderer);
    ~RenderTarget() { destroySwapchains(); }
    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;

    // (Re)creates the swapchain for both eyes side by side, eyeWidth x eyeHeight each.
    bool ensureSwapchains(XrSession session, uint32_t eyeWidth, uint32_t eyeHeight);
    void destroySwapchains();

    // Renders the draw list and fills each view's subImage. Returns false if nothing should be
    // submitted this frame.
    bool render(const EyeViews& eyes, const SceneDraws& scene,
                std::array<XrCompositionLayerProjectionView, 2>& views);

private:
    bool _configureSurface(ANativeWindowPtr window, uint32_t width, uint32_t height);
    void _releaseSurface();
    // Uploads the scene mesh into new buffers when its generation changed.
    void _updateMesh(const SceneMeshView& mesh);

    Renderer& _renderer;
    uint32_t _eyeWidth = 0;
    uint32_t _eyeHeight = 0;
    bool _swapchainFailed = false;

    // Destroyed in reverse declaration order: depth texture, Dawn surface, window, swapchain, the
    // swapchain's Java Surface, then the buffers.
    wgpu::Buffer _uniformBuffer;
    wgpu::Buffer
            _lineBuffer;  // The frame's line vertices (kMaxLineVertices), rewritten each frame.
    wgpu::BindGroup _bindGroup;
    // The scene mesh, rebuilt in new buffers on each generation (WebGPU keeps the old ones alive
    // until the GPU is done with them, so they're never written while in flight).
    wgpu::Buffer _meshVertexBuffer;
    wgpu::Buffer _meshIndexBuffer;
    uint32_t _meshIndexCount = 0;
    uint64_t _meshGeneration = 0;
    bool _loggedMeshUpload = false;
    GlobalRefPtr _surfaceRef;  // The swapchain's Java Surface.
    XrSwapchainPtr _swapchain;
    ANativeWindowPtr _window;
    wgpu::Surface _surface;
    wgpu::Texture _depthTexture;
};

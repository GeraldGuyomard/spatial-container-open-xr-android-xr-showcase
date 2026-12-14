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
// Call order: Initialize -> SessionBinding -> (xrCreateSession) -> CreateTarget per container ->
// per frame and container: EnsureSwapchains + Render. Targets are destroyed before the session,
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
    explicit Renderer(JavaVM* vm) : vm_(vm) {}
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Creates the EGL context for the session binding and the WebGPU device.
    bool Initialize(XrInstance instance, XrSystemId systemId);

    // Graphics binding structure to chain into XrSessionCreateInfo (valid after Initialize).
    const void* SessionBinding() const { return &binding_; }

    // Resources for one more container (valid after Initialize).
    std::unique_ptr<RenderTarget> CreateTarget();

private:
    friend class RenderTarget;

    bool CreateEglContext();
    bool InitializeDawn();
    // (Re)creates the pipelines when a surface reports another format.
    void EnsurePipelines(wgpu::TextureFormat format);

    JavaVM* vm_ = nullptr;
    PFN_xrCreateSwapchainAndroidSurfaceKHR xrCreateSwapchainAndroidSurfaceKHR_ = nullptr;

    // Members are destroyed in reverse order: the Dawn objects (last created first), then EGL.

    // EGL context used only to satisfy the session graphics binding.
    EglDisplayPtr eglDisplay_;
    EglContextPtr eglContext_;
    EglSurfacePtr eglSurface_;
    EGLConfig eglConfig_ = nullptr;
    XrGraphicsBindingOpenGLESAndroidKHR binding_{XR_TYPE_GRAPHICS_BINDING_OPENGL_ES_ANDROID_KHR};

    wgpu::Instance instance_;
    wgpu::Adapter adapter_;
    wgpu::Device device_;
    wgpu::Queue queue_;
    wgpu::BindGroupLayout bindGroupLayout_;
    wgpu::Buffer cubeVertexBuffer_;
    wgpu::Buffer cubeIndexBuffer_;
    uint32_t cubeIndexCount_ = 0;
    wgpu::TextureFormat surfaceFormat_ = wgpu::TextureFormat::Undefined;
    wgpu::RenderPipeline litPipeline_;
    wgpu::RenderPipeline linePipeline_;
};

// The surface swapchain, depth texture, uniforms and line vertices of one container. Every
// container submits its own layer in the same frame, so containers can't share swapchains. The
// device, pipelines and geometry come from the Renderer, which outlives every target.
class RenderTarget
{
public:
    explicit RenderTarget(Renderer& renderer);
    ~RenderTarget() { DestroySwapchains(); }
    RenderTarget(const RenderTarget&) = delete;
    RenderTarget& operator=(const RenderTarget&) = delete;

    // (Re)creates the swapchain for both eyes side by side, eyeWidth x eyeHeight each.
    bool EnsureSwapchains(XrSession session, uint32_t eyeWidth, uint32_t eyeHeight);
    void DestroySwapchains();

    // Renders the draw list and fills each view's subImage. Returns false if nothing should be
    // submitted this frame.
    bool Render(const EyeViews& eyes, const SceneDraws& scene,
                std::array<XrCompositionLayerProjectionView, 2>& views);

private:
    bool ConfigureSurface(ANativeWindowPtr window, uint32_t width, uint32_t height);
    void ReleaseSurface();

    Renderer& r_;
    uint32_t eyeWidth_ = 0;
    uint32_t eyeHeight_ = 0;
    bool swapchainFailed_ = false;

    // Destroyed in reverse declaration order: depth texture, Dawn surface, window, swapchain, the
    // swapchain's Java Surface, then the buffers.
    wgpu::Buffer uniformBuffer_;
    wgpu::Buffer
            lineBuffer_;  // The frame's line vertices (kMaxLineVertices), rewritten each frame.
    wgpu::BindGroup bindGroup_;
    GlobalRefPtr surfaceRef_;  // The swapchain's Java Surface.
    XrSwapchainPtr swapchain_;
    ANativeWindowPtr window_;
    wgpu::Surface surface_;
    wgpu::Texture depthTexture_;
};

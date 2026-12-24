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

// Renderer and RenderTarget: see renderer.h.

#include "renderer.h"

#include <android/native_window_jni.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "log.h"
#include "scene_wgsl.h"  // Generated from shaders/scene.wgsl (CMakeLists.txt).

namespace
{

template <typename T>
bool loadXrFunction(XrInstance instance, const char* name, T* function)
{
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name,
                                        reinterpret_cast<PFN_xrVoidFunction*>(function))))
    {
        LOGE("Missing OpenXR function %s", name);
        return false;
    }
    return true;
}

wgpu::Buffer createBuffer(const wgpu::Device& device, wgpu::BufferUsage usage, const void* data,
                          uint64_t size)
{
    wgpu::BufferDescriptor descriptor{};
    descriptor.usage = usage | wgpu::BufferUsage::CopyDst;
    descriptor.size = (size + 3) & ~3ull;
    wgpu::Buffer buffer = device.CreateBuffer(&descriptor);
    if (data != nullptr) device.GetQueue().WriteBuffer(buffer, 0, data, descriptor.size);
    return buffer;
}

}  // namespace

bool Renderer::initialize(XrInstance instance, XrSystemId systemId)
{
    PFN_xrGetOpenGLESGraphicsRequirementsKHR getRequirements = nullptr;
    if (!loadXrFunction(instance, "xrGetOpenGLESGraphicsRequirementsKHR", &getRequirements) ||
        !loadXrFunction(instance, "xrCreateSwapchainAndroidSurfaceKHR",
                        &_xrCreateSwapchainAndroidSurfaceKHR))
    {
        return false;
    }
    // Required before xrCreateSession, even though GL never renders.
    XrGraphicsRequirementsOpenGLESKHR requirements{XR_TYPE_GRAPHICS_REQUIREMENTS_OPENGL_ES_KHR};
    if (XR_FAILED(getRequirements(instance, systemId, &requirements)))
    {
        LOGE("xrGetOpenGLESGraphicsRequirementsKHR failed");
        return false;
    }
    if (!_createEglContext() || !_initializeDawn()) return false;
    _binding.display = _eglDisplay.get();
    _binding.config = _eglConfig;
    _binding.context = _eglContext.get();
    return true;
}

bool Renderer::_createEglContext()
{
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) == EGL_FALSE)
        return false;
    _eglDisplay = EglDisplayPtr(display);

    const std::array<EGLint, 13> configAttribs{EGL_RENDERABLE_TYPE,
                                               EGL_OPENGL_ES3_BIT,
                                               EGL_SURFACE_TYPE,
                                               EGL_PBUFFER_BIT,
                                               EGL_RED_SIZE,
                                               8,
                                               EGL_GREEN_SIZE,
                                               8,
                                               EGL_BLUE_SIZE,
                                               8,
                                               EGL_ALPHA_SIZE,
                                               8,
                                               EGL_NONE};
    EGLint numConfigs = 0;
    if (eglChooseConfig(display, configAttribs.data(), &_eglConfig, 1, &numConfigs) == EGL_FALSE ||
        numConfigs == 0)
    {
        LOGE("eglChooseConfig failed");
        return false;
    }
    const std::array<EGLint, 3> contextAttribs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    _eglContext = EglContextPtr(
            eglCreateContext(display, _eglConfig, EGL_NO_CONTEXT, contextAttribs.data()),
            EglContextDeleter{display});
    const std::array<EGLint, 5> surfaceAttribs{EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    _eglSurface = EglSurfacePtr(eglCreatePbufferSurface(display, _eglConfig, surfaceAttribs.data()),
                                EglSurfaceDeleter{display});
    if (_eglContext == nullptr || _eglSurface == nullptr ||
        eglMakeCurrent(display, _eglSurface.get(), _eglSurface.get(), _eglContext.get()) ==
                EGL_FALSE)
    {
        LOGE("Failed to create the EGL context for the session binding");
        return false;
    }
    return true;
}

bool Renderer::_initializeDawn()
{
    static constexpr auto kTimedWaitAny = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor instanceDescriptor{};
    instanceDescriptor.requiredFeatureCount = 1;
    instanceDescriptor.requiredFeatures = &kTimedWaitAny;
    _instance = wgpu::CreateInstance(&instanceDescriptor);
    if (_instance == nullptr)
    {
        LOGE("wgpu::CreateInstance failed");
        return false;
    }

    wgpu::RequestAdapterOptions adapterOptions{};
    adapterOptions.backendType = wgpu::BackendType::Vulkan;
    _instance.WaitAny(
            _instance.RequestAdapter(&adapterOptions, wgpu::CallbackMode::WaitAnyOnly,
                                     [this](wgpu::RequestAdapterStatus status,
                                            wgpu::Adapter adapter, wgpu::StringView message)
                                     {
                                         if (status != wgpu::RequestAdapterStatus::Success)
                                         {
                                             LOGE("RequestAdapter failed: %s",
                                                  std::string(message).c_str());
                                             return;
                                         }
                                         _adapter = std::move(adapter);
                                     }),
            UINT64_MAX);
    if (_adapter == nullptr) return false;

    wgpu::AdapterInfo info;
    _adapter.GetInfo(&info);
    LOGI("WebGPU adapter: %s", std::string(info.device).c_str());

    wgpu::DeviceDescriptor deviceDescriptor{};
    deviceDescriptor.SetDeviceLostCallback(
            wgpu::CallbackMode::AllowSpontaneous,
            [](const wgpu::Device&, wgpu::DeviceLostReason reason, wgpu::StringView message)
            {
                // Destroyed is the normal teardown when the session ends.
                if (reason == wgpu::DeviceLostReason::Destroyed) return;
                LOGE("WebGPU device lost (%d): %s", static_cast<int>(reason),
                     std::string(message).c_str());
            });
    deviceDescriptor.SetUncapturedErrorCallback(
            [](const wgpu::Device&, wgpu::ErrorType type, wgpu::StringView message)
            {
                LOGE("WebGPU error (%d): %s", static_cast<int>(type), std::string(message).c_str());
            });
    _instance.WaitAny(_adapter.RequestDevice(&deviceDescriptor, wgpu::CallbackMode::WaitAnyOnly,
                                             [this](wgpu::RequestDeviceStatus status,
                                                    wgpu::Device device, wgpu::StringView message)
                                             {
                                                 if (status != wgpu::RequestDeviceStatus::Success)
                                                 {
                                                     LOGE("RequestDevice failed: %s",
                                                          std::string(message).c_str());
                                                     return;
                                                 }
                                                 _device = std::move(device);
                                             }),
                      UINT64_MAX);
    if (_device == nullptr) return false;
    _queue = _device.GetQueue();

    std::vector<Vertex> cubeVertices;
    std::vector<uint16_t> cubeIndices;
    buildCube(&cubeVertices, &cubeIndices);
    _cubeIndexCount = static_cast<uint32_t>(cubeIndices.size());
    _cubeVertexBuffer = createBuffer(_device, wgpu::BufferUsage::Vertex, cubeVertices.data(),
                                     cubeVertices.size() * sizeof(Vertex));
    _cubeIndexBuffer = createBuffer(_device, wgpu::BufferUsage::Index, cubeIndices.data(),
                                    cubeIndices.size() * sizeof(uint16_t));

    wgpu::BindGroupLayoutEntry layoutEntry{};
    layoutEntry.binding = 0;
    layoutEntry.visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment;
    layoutEntry.buffer.type = wgpu::BufferBindingType::Uniform;
    layoutEntry.buffer.hasDynamicOffset = true;
    layoutEntry.buffer.minBindingSize = sizeof(Uniforms);
    wgpu::BindGroupLayoutDescriptor layoutDescriptor{};
    layoutDescriptor.entryCount = 1;
    layoutDescriptor.entries = &layoutEntry;
    _bindGroupLayout = _device.CreateBindGroupLayout(&layoutDescriptor);
    return true;
}

std::unique_ptr<RenderTarget> Renderer::createTarget()
{
    return std::make_unique<RenderTarget>(*this);
}

void Renderer::_ensurePipelines(wgpu::TextureFormat format)
{
    if (format == _surfaceFormat && _litPipeline != nullptr) return;
    _surfaceFormat = format;

    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = kSceneWgsl;
    wgpu::ShaderModuleDescriptor shaderDescriptor{};
    shaderDescriptor.nextInChain = &wgsl;
    wgpu::ShaderModule shader = _device.CreateShaderModule(&shaderDescriptor);

    wgpu::PipelineLayoutDescriptor pipelineLayoutDescriptor{};
    pipelineLayoutDescriptor.bindGroupLayoutCount = 1;
    pipelineLayoutDescriptor.bindGroupLayouts = &_bindGroupLayout;
    wgpu::PipelineLayout pipelineLayout = _device.CreatePipelineLayout(&pipelineLayoutDescriptor);

    // Shader locations 0, 1, 2: position, normal, colour.
    constexpr std::array<uint64_t, 3> kOffsets{offsetof(Vertex, position), offsetof(Vertex, normal),
                                               offsetof(Vertex, color)};
    std::array<wgpu::VertexAttribute, 3> attributes{};
    for (uint32_t i = 0; i < attributes.size(); ++i)
    {
        attributes[i].format = wgpu::VertexFormat::Float32x3;
        attributes[i].offset = kOffsets[i];
        attributes[i].shaderLocation = i;
    }
    wgpu::VertexBufferLayout vertexLayout{};
    vertexLayout.arrayStride = sizeof(Vertex);
    vertexLayout.attributeCount = attributes.size();
    vertexLayout.attributes = attributes.data();

    wgpu::ColorTargetState colorTarget{};
    colorTarget.format = _surfaceFormat;

    wgpu::DepthStencilState depthStencil{};
    depthStencil.format = wgpu::TextureFormat::Depth24Plus;
    depthStencil.depthWriteEnabled = wgpu::OptionalBool::True;
    depthStencil.depthCompare = wgpu::CompareFunction::Less;

    auto create = [&](const char* fragmentEntry, wgpu::PrimitiveTopology topology)
    {
        wgpu::FragmentState fragment{};
        fragment.module = shader;
        fragment.entryPoint = fragmentEntry;
        fragment.targetCount = 1;
        fragment.targets = &colorTarget;

        wgpu::RenderPipelineDescriptor descriptor{};
        descriptor.layout = pipelineLayout;
        descriptor.vertex.module = shader;
        descriptor.vertex.entryPoint = "vs_main";
        descriptor.vertex.bufferCount = 1;
        descriptor.vertex.buffers = &vertexLayout;
        descriptor.fragment = &fragment;
        descriptor.primitive.topology = topology;
        descriptor.primitive.cullMode = topology == wgpu::PrimitiveTopology::TriangleList
                                                ? wgpu::CullMode::Back
                                                : wgpu::CullMode::None;
        descriptor.depthStencil = &depthStencil;
        return _device.CreateRenderPipeline(&descriptor);
    };
    _litPipeline = create("fs_lit", wgpu::PrimitiveTopology::TriangleList);
    _linePipeline = create("fs_unlit", wgpu::PrimitiveTopology::LineList);
}

RenderTarget::RenderTarget(Renderer& renderer) : _renderer(renderer)
{
    // One uniform buffer and line buffer per target: each container is drawn with its own
    // transforms and lines.
    _uniformBuffer = createBuffer(_renderer._device, wgpu::BufferUsage::Uniform, nullptr,
                                  kUniformBufferSize);
    _lineBuffer = createBuffer(_renderer._device, wgpu::BufferUsage::Vertex, nullptr,
                               kMaxLineVertices * sizeof(Vertex));
    wgpu::BindGroupEntry entry{};
    entry.binding = 0;
    entry.buffer = _uniformBuffer;
    entry.size = sizeof(Uniforms);
    wgpu::BindGroupDescriptor bindGroupDescriptor{};
    bindGroupDescriptor.layout = _renderer._bindGroupLayout;
    bindGroupDescriptor.entryCount = 1;
    bindGroupDescriptor.entries = &entry;
    _bindGroup = _renderer._device.CreateBindGroup(&bindGroupDescriptor);
}

bool RenderTarget::ensureSwapchains(XrSession session, uint32_t eyeWidth, uint32_t eyeHeight)
{
    if (_swapchain && eyeWidth == _eyeWidth && eyeHeight == _eyeHeight)
    {
        return true;
    }
    destroySwapchains();
    if (_swapchainFailed) return false;
    _swapchainFailed = true;  // Cleared on success, so a failure is not retried every frame.

    // Both eyes share one surface, side by side. The surface's producer (Dawn) defines the
    // image format, so the runtime requires the format-related fields to be zero.
    XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    createInfo.width = eyeWidth * 2;
    createInfo.height = eyeHeight;
    XrSwapchain swapchain = XR_NULL_HANDLE;
    jobject surface = nullptr;
    const XrResult result = _renderer._xrCreateSwapchainAndroidSurfaceKHR(session, &createInfo,
                                                                          &swapchain, &surface);
    if (XR_FAILED(result))
    {
        LOGE("xrCreateSwapchainAndroidSurfaceKHR failed: %d", result);
        return false;
    }
    _swapchain = XrSwapchainPtr(swapchain);
    JNIEnv* env = nullptr;
    _renderer._vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);  // Attached by XrApp.
    _surfaceRef = GlobalRefPtr(env->NewGlobalRef(surface), GlobalRefDeleter{_renderer._vm});

    if (!_configureSurface(ANativeWindowPtr(ANativeWindow_fromSurface(env, _surfaceRef.get())),
                           createInfo.width, createInfo.height))
    {
        return false;
    }

    _eyeWidth = eyeWidth;
    _eyeHeight = eyeHeight;
    _swapchainFailed = false;
    LOGI("Surface swapchain %ux%u per eye (no layer depth)", eyeWidth, eyeHeight);
    return true;
}

void RenderTarget::destroySwapchains()
{
    _releaseSurface();
    _swapchain.reset();
    _surfaceRef.reset();
    _eyeWidth = _eyeHeight = 0;
}

bool RenderTarget::_configureSurface(ANativeWindowPtr window, uint32_t width, uint32_t height)
{
    _releaseSurface();
    if (window == nullptr)
    {
        LOGE("ANativeWindow_fromSurface failed");
        return false;
    }
    _window = std::move(window);

    wgpu::SurfaceSourceAndroidNativeWindow source{};
    source.window = _window.get();
    wgpu::SurfaceDescriptor surfaceDescriptor{};
    surfaceDescriptor.nextInChain = &source;
    _surface = _renderer._instance.CreateSurface(&surfaceDescriptor);
    if (_surface == nullptr)
    {
        LOGE("Failed to create the WebGPU surface");
        _releaseSurface();
        return false;
    }

    wgpu::SurfaceCapabilities capabilities;
    _surface.GetCapabilities(_renderer._adapter, &capabilities);
    if (capabilities.formatCount == 0)
    {
        LOGE("Surface reports no formats");
        _releaseSurface();
        return false;
    }
    const wgpu::TextureFormat format = capabilities.formats[0];
    wgpu::CompositeAlphaMode alphaMode = capabilities.alphaModes[0];
    for (size_t i = 0; i < capabilities.alphaModeCount; ++i)
    {
        if (capabilities.alphaModes[i] == wgpu::CompositeAlphaMode::Premultiplied)
        {
            alphaMode = wgpu::CompositeAlphaMode::Premultiplied;
        }
    }

    wgpu::SurfaceConfiguration config{};
    config.device = _renderer._device;
    config.format = format;
    config.width = width;
    config.height = height;
    config.alphaMode = alphaMode;
    config.presentMode = wgpu::PresentMode::Fifo;
    _surface.Configure(&config);
    LOGI("Surface configured %ux%u, format %d, alpha mode %d", width, height,
         static_cast<int>(format), static_cast<int>(alphaMode));

    _renderer._ensurePipelines(format);  // Shared by all targets.

    wgpu::TextureDescriptor depthDescriptor{};
    depthDescriptor.size = {width, height, 1};
    depthDescriptor.format = wgpu::TextureFormat::Depth24Plus;
    depthDescriptor.usage = wgpu::TextureUsage::RenderAttachment;
    _depthTexture = _renderer._device.CreateTexture(&depthDescriptor);
    return true;
}

void RenderTarget::_releaseSurface()
{
    if (_surface != nullptr)
    {
        _surface.Unconfigure();
        _surface = nullptr;
    }
    _depthTexture = nullptr;
    _window.reset();
}

void RenderTarget::_updateMesh(const SceneMeshView& mesh)
{
    if (mesh.generation == _meshGeneration) return;
    _meshGeneration = mesh.generation;
    _meshIndexCount = 0;
    _meshVertexBuffer = nullptr;
    _meshIndexBuffer = nullptr;
    if (mesh.vertices.empty() || mesh.lineIndices.empty()) return;
    const auto start = std::chrono::steady_clock::now();

    // New buffers written straight through their mapped memory: one copy, no staging, and never
    // a buffer the GPU may still be reading (the old ones live until the GPU is done with them).
    wgpu::BufferDescriptor vertexDescriptor{};
    vertexDescriptor.usage = wgpu::BufferUsage::Vertex;
    vertexDescriptor.size = mesh.vertices.size_bytes();
    vertexDescriptor.mappedAtCreation = true;
    _meshVertexBuffer = _renderer._device.CreateBuffer(&vertexDescriptor);
    std::copy(
            mesh.vertices.begin(), mesh.vertices.end(),
            static_cast<Vertex*>(_meshVertexBuffer.GetMappedRange(0, mesh.vertices.size_bytes())));
    _meshVertexBuffer.Unmap();

    wgpu::BufferDescriptor indexDescriptor{};
    indexDescriptor.usage = wgpu::BufferUsage::Index;
    indexDescriptor.size = mesh.lineIndices.size_bytes();
    indexDescriptor.mappedAtCreation = true;
    _meshIndexBuffer = _renderer._device.CreateBuffer(&indexDescriptor);
    std::copy(mesh.lineIndices.begin(), mesh.lineIndices.end(),
              static_cast<uint32_t*>(
                      _meshIndexBuffer.GetMappedRange(0, mesh.lineIndices.size_bytes())));
    _meshIndexBuffer.Unmap();
    _meshIndexCount = static_cast<uint32_t>(mesh.lineIndices.size());

    if (!_loggedMeshUpload)
    {
        LOGI("Scene mesh upload on the render thread: %zu vertices, %zu indices in %.2f ms",
             mesh.vertices.size(), mesh.lineIndices.size(),
             std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start)
                     .count());
        _loggedMeshUpload = true;
    }
}

bool RenderTarget::render(const EyeViews& eyes, const SceneDraws& scene,
                          std::array<XrCompositionLayerProjectionView, 2>& views)
{
    if (_surface == nullptr) return false;
    _updateMesh(scene.mesh);

    std::vector<uint8_t> uniformData(kUniformBufferSize);
    packUniforms(eyes, scene, uniformData);
    _renderer._queue.WriteBuffer(_uniformBuffer, 0, uniformData.data(), uniformData.size());
    const auto lineCount =
            static_cast<uint32_t>(std::min<size_t>(scene.lines.size(), kMaxLineVertices));
    if (lineCount > 0)
    {
        _renderer._queue.WriteBuffer(_lineBuffer, 0, scene.lines.data(),
                                     lineCount * sizeof(Vertex));
    }
    const auto drawCount = static_cast<uint32_t>(std::min<size_t>(scene.draws.size(), kMaxDraws));

    wgpu::SurfaceTexture surfaceTexture;
    _surface.GetCurrentTexture(&surfaceTexture);
    if (surfaceTexture.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessOptimal &&
        surfaceTexture.status != wgpu::SurfaceGetCurrentTextureStatus::SuccessSuboptimal)
    {
        LOGE("GetCurrentTexture failed: %d", static_cast<int>(surfaceTexture.status));
        return false;
    }

    wgpu::RenderPassColorAttachment colorAttachment{};
    colorAttachment.view = surfaceTexture.texture.CreateView();
    colorAttachment.loadOp = wgpu::LoadOp::Clear;
    colorAttachment.storeOp = wgpu::StoreOp::Store;
    colorAttachment.clearValue = {0, 0, 0, 0};  // Transparent around the content.
    wgpu::RenderPassDepthStencilAttachment depthAttachment{};
    depthAttachment.view = _depthTexture.CreateView();
    depthAttachment.depthLoadOp = wgpu::LoadOp::Clear;
    depthAttachment.depthStoreOp = wgpu::StoreOp::Discard;
    depthAttachment.depthClearValue = 1.0f;
    wgpu::RenderPassDescriptor passDescriptor{};
    passDescriptor.colorAttachmentCount = 1;
    passDescriptor.colorAttachments = &colorAttachment;
    passDescriptor.depthStencilAttachment = &depthAttachment;

    wgpu::CommandEncoder encoder = _renderer._device.CreateCommandEncoder();
    wgpu::RenderPassEncoder pass = encoder.BeginRenderPass(&passDescriptor);
    for (uint32_t eye = 0; eye < 2; ++eye)
    {
        const EyeView& view = eyes[eye];
        pass.SetViewport(static_cast<float>(view.viewportX), static_cast<float>(view.viewportY),
                         static_cast<float>(view.viewportWidth),
                         static_cast<float>(view.viewportHeight), 0.0f, 1.0f);
        pass.SetScissorRect(view.viewportX, view.viewportY, view.viewportWidth,
                            view.viewportHeight);

        for (uint32_t i = 0; i < drawCount; ++i)
        {
            const Draw& draw = scene.draws[i];
            const uint32_t offset = uniformOffset(eye, i);
            if (draw.mesh == Draw::Mesh::Lines)
            {
                if (lineCount == 0) continue;
                pass.SetPipeline(_renderer._linePipeline);
                pass.SetBindGroup(0, _bindGroup, 1, &offset);
                pass.SetVertexBuffer(0, _lineBuffer);
                pass.Draw(lineCount);
            }
            else if (draw.mesh == Draw::Mesh::SceneMesh)
            {
                if (_meshIndexCount == 0) continue;
                pass.SetPipeline(_renderer._linePipeline);
                pass.SetBindGroup(0, _bindGroup, 1, &offset);
                pass.SetVertexBuffer(0, _meshVertexBuffer);
                pass.SetIndexBuffer(_meshIndexBuffer, wgpu::IndexFormat::Uint32);
                pass.DrawIndexed(_meshIndexCount);
            }
            else
            {
                pass.SetPipeline(_renderer._litPipeline);
                pass.SetBindGroup(0, _bindGroup, 1, &offset);
                pass.SetVertexBuffer(0, _renderer._cubeVertexBuffer);
                pass.SetIndexBuffer(_renderer._cubeIndexBuffer, wgpu::IndexFormat::Uint16);
                pass.DrawIndexed(_renderer._cubeIndexCount);
            }
        }
    }
    pass.End();
    wgpu::CommandBuffer commands = encoder.Finish();
    _renderer._queue.Submit(1, &commands);
    _surface.Present();

    for (uint32_t eye = 0; eye < 2; ++eye)
    {
        views[eye].subImage.swapchain = _swapchain.get();
        views[eye].subImage.imageRect.offset = {static_cast<int32_t>(eyes[eye].viewportX), 0};
        views[eye].subImage.imageRect.extent = {static_cast<int32_t>(eyes[eye].viewportWidth),
                                                static_cast<int32_t>(eyes[eye].viewportHeight)};
        views[eye].subImage.imageArrayIndex = 0;
    }
    return true;
}

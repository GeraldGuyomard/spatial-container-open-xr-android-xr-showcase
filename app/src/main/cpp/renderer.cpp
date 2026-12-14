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
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "log.h"
#include "scene_wgsl.h"  // Generated from shaders/scene.wgsl (CMakeLists.txt).

namespace
{

template <typename T>
bool LoadXrFunction(XrInstance instance, const char* name, T* function)
{
    if (XR_FAILED(xrGetInstanceProcAddr(instance, name,
                                        reinterpret_cast<PFN_xrVoidFunction*>(function))))
    {
        LOGE("Missing OpenXR function %s", name);
        return false;
    }
    return true;
}

wgpu::Buffer CreateBuffer(const wgpu::Device& device, wgpu::BufferUsage usage, const void* data,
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

bool Renderer::Initialize(XrInstance instance, XrSystemId systemId)
{
    PFN_xrGetOpenGLESGraphicsRequirementsKHR getRequirements = nullptr;
    if (!LoadXrFunction(instance, "xrGetOpenGLESGraphicsRequirementsKHR", &getRequirements) ||
        !LoadXrFunction(instance, "xrCreateSwapchainAndroidSurfaceKHR",
                        &xrCreateSwapchainAndroidSurfaceKHR_))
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
    if (!CreateEglContext() || !InitializeDawn()) return false;
    binding_.display = eglDisplay_.get();
    binding_.config = eglConfig_;
    binding_.context = eglContext_.get();
    return true;
}

bool Renderer::CreateEglContext()
{
    const EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (display == EGL_NO_DISPLAY || eglInitialize(display, nullptr, nullptr) == EGL_FALSE)
        return false;
    eglDisplay_ = EglDisplayPtr(display);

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
    if (eglChooseConfig(display, configAttribs.data(), &eglConfig_, 1, &numConfigs) == EGL_FALSE ||
        numConfigs == 0)
    {
        LOGE("eglChooseConfig failed");
        return false;
    }
    const std::array<EGLint, 3> contextAttribs{EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    eglContext_ = EglContextPtr(
            eglCreateContext(display, eglConfig_, EGL_NO_CONTEXT, contextAttribs.data()),
            EglContextDeleter{display});
    const std::array<EGLint, 5> surfaceAttribs{EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    eglSurface_ = EglSurfacePtr(eglCreatePbufferSurface(display, eglConfig_, surfaceAttribs.data()),
                                EglSurfaceDeleter{display});
    if (eglContext_ == nullptr || eglSurface_ == nullptr ||
        eglMakeCurrent(display, eglSurface_.get(), eglSurface_.get(), eglContext_.get()) ==
                EGL_FALSE)
    {
        LOGE("Failed to create the EGL context for the session binding");
        return false;
    }
    return true;
}

bool Renderer::InitializeDawn()
{
    static constexpr auto kTimedWaitAny = wgpu::InstanceFeatureName::TimedWaitAny;
    wgpu::InstanceDescriptor instanceDescriptor{};
    instanceDescriptor.requiredFeatureCount = 1;
    instanceDescriptor.requiredFeatures = &kTimedWaitAny;
    instance_ = wgpu::CreateInstance(&instanceDescriptor);
    if (instance_ == nullptr)
    {
        LOGE("wgpu::CreateInstance failed");
        return false;
    }

    wgpu::RequestAdapterOptions adapterOptions{};
    adapterOptions.backendType = wgpu::BackendType::Vulkan;
    instance_.WaitAny(
            instance_.RequestAdapter(&adapterOptions, wgpu::CallbackMode::WaitAnyOnly,
                                     [this](wgpu::RequestAdapterStatus status,
                                            wgpu::Adapter adapter, wgpu::StringView message)
                                     {
                                         if (status != wgpu::RequestAdapterStatus::Success)
                                         {
                                             LOGE("RequestAdapter failed: %s",
                                                  std::string(message).c_str());
                                             return;
                                         }
                                         adapter_ = std::move(adapter);
                                     }),
            UINT64_MAX);
    if (adapter_ == nullptr) return false;

    wgpu::AdapterInfo info;
    adapter_.GetInfo(&info);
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
    instance_.WaitAny(adapter_.RequestDevice(&deviceDescriptor, wgpu::CallbackMode::WaitAnyOnly,
                                             [this](wgpu::RequestDeviceStatus status,
                                                    wgpu::Device device, wgpu::StringView message)
                                             {
                                                 if (status != wgpu::RequestDeviceStatus::Success)
                                                 {
                                                     LOGE("RequestDevice failed: %s",
                                                          std::string(message).c_str());
                                                     return;
                                                 }
                                                 device_ = std::move(device);
                                             }),
                      UINT64_MAX);
    if (device_ == nullptr) return false;
    queue_ = device_.GetQueue();

    std::vector<Vertex> cubeVertices;
    std::vector<uint16_t> cubeIndices;
    BuildCube(&cubeVertices, &cubeIndices);
    cubeIndexCount_ = static_cast<uint32_t>(cubeIndices.size());
    cubeVertexBuffer_ = CreateBuffer(device_, wgpu::BufferUsage::Vertex, cubeVertices.data(),
                                     cubeVertices.size() * sizeof(Vertex));
    cubeIndexBuffer_ = CreateBuffer(device_, wgpu::BufferUsage::Index, cubeIndices.data(),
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
    bindGroupLayout_ = device_.CreateBindGroupLayout(&layoutDescriptor);
    return true;
}

std::unique_ptr<RenderTarget> Renderer::CreateTarget()
{
    return std::make_unique<RenderTarget>(*this);
}

void Renderer::EnsurePipelines(wgpu::TextureFormat format)
{
    if (format == surfaceFormat_ && litPipeline_ != nullptr) return;
    surfaceFormat_ = format;

    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = kSceneWgsl;
    wgpu::ShaderModuleDescriptor shaderDescriptor{};
    shaderDescriptor.nextInChain = &wgsl;
    wgpu::ShaderModule shader = device_.CreateShaderModule(&shaderDescriptor);

    wgpu::PipelineLayoutDescriptor pipelineLayoutDescriptor{};
    pipelineLayoutDescriptor.bindGroupLayoutCount = 1;
    pipelineLayoutDescriptor.bindGroupLayouts = &bindGroupLayout_;
    wgpu::PipelineLayout pipelineLayout = device_.CreatePipelineLayout(&pipelineLayoutDescriptor);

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
    colorTarget.format = surfaceFormat_;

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
        return device_.CreateRenderPipeline(&descriptor);
    };
    litPipeline_ = create("fs_lit", wgpu::PrimitiveTopology::TriangleList);
    linePipeline_ = create("fs_unlit", wgpu::PrimitiveTopology::LineList);
}

RenderTarget::RenderTarget(Renderer& renderer) : r_(renderer)
{
    // One uniform buffer and line buffer per target: each container is drawn with its own
    // transforms and lines.
    uniformBuffer_ =
            CreateBuffer(r_.device_, wgpu::BufferUsage::Uniform, nullptr, kUniformBufferSize);
    lineBuffer_ = CreateBuffer(r_.device_, wgpu::BufferUsage::Vertex, nullptr,
                               kMaxLineVertices * sizeof(Vertex));
    wgpu::BindGroupEntry entry{};
    entry.binding = 0;
    entry.buffer = uniformBuffer_;
    entry.size = sizeof(Uniforms);
    wgpu::BindGroupDescriptor bindGroupDescriptor{};
    bindGroupDescriptor.layout = r_.bindGroupLayout_;
    bindGroupDescriptor.entryCount = 1;
    bindGroupDescriptor.entries = &entry;
    bindGroup_ = r_.device_.CreateBindGroup(&bindGroupDescriptor);
}

bool RenderTarget::EnsureSwapchains(XrSession session, uint32_t eyeWidth, uint32_t eyeHeight)
{
    if (swapchain_ && eyeWidth == eyeWidth_ && eyeHeight == eyeHeight_)
    {
        return true;
    }
    DestroySwapchains();
    if (swapchainFailed_) return false;
    swapchainFailed_ = true;  // Cleared on success, so a failure is not retried every frame.

    // Both eyes share one surface, side by side. The surface's producer (Dawn) defines the
    // image format, so the runtime requires the format-related fields to be zero.
    XrSwapchainCreateInfo createInfo{XR_TYPE_SWAPCHAIN_CREATE_INFO};
    createInfo.usageFlags = XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
    createInfo.width = eyeWidth * 2;
    createInfo.height = eyeHeight;
    XrSwapchain swapchain = XR_NULL_HANDLE;
    jobject surface = nullptr;
    const XrResult result =
            r_.xrCreateSwapchainAndroidSurfaceKHR_(session, &createInfo, &swapchain, &surface);
    if (XR_FAILED(result))
    {
        LOGE("xrCreateSwapchainAndroidSurfaceKHR failed: %d", result);
        return false;
    }
    swapchain_ = XrSwapchainPtr(swapchain);
    JNIEnv* env = nullptr;
    r_.vm_->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);  // Attached by XrApp.
    surfaceRef_ = GlobalRefPtr(env->NewGlobalRef(surface), GlobalRefDeleter{r_.vm_});

    if (!ConfigureSurface(ANativeWindowPtr(ANativeWindow_fromSurface(env, surfaceRef_.get())),
                          createInfo.width, createInfo.height))
    {
        return false;
    }

    eyeWidth_ = eyeWidth;
    eyeHeight_ = eyeHeight;
    swapchainFailed_ = false;
    LOGI("Surface swapchain %ux%u per eye (no layer depth)", eyeWidth, eyeHeight);
    return true;
}

void RenderTarget::DestroySwapchains()
{
    ReleaseSurface();
    swapchain_.reset();
    surfaceRef_.reset();
    eyeWidth_ = eyeHeight_ = 0;
}

bool RenderTarget::ConfigureSurface(ANativeWindowPtr window, uint32_t width, uint32_t height)
{
    ReleaseSurface();
    if (window == nullptr)
    {
        LOGE("ANativeWindow_fromSurface failed");
        return false;
    }
    window_ = std::move(window);

    wgpu::SurfaceSourceAndroidNativeWindow source{};
    source.window = window_.get();
    wgpu::SurfaceDescriptor surfaceDescriptor{};
    surfaceDescriptor.nextInChain = &source;
    surface_ = r_.instance_.CreateSurface(&surfaceDescriptor);
    if (surface_ == nullptr)
    {
        LOGE("Failed to create the WebGPU surface");
        ReleaseSurface();
        return false;
    }

    wgpu::SurfaceCapabilities capabilities;
    surface_.GetCapabilities(r_.adapter_, &capabilities);
    if (capabilities.formatCount == 0)
    {
        LOGE("Surface reports no formats");
        ReleaseSurface();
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
    config.device = r_.device_;
    config.format = format;
    config.width = width;
    config.height = height;
    config.alphaMode = alphaMode;
    config.presentMode = wgpu::PresentMode::Fifo;
    surface_.Configure(&config);
    LOGI("Surface configured %ux%u, format %d, alpha mode %d", width, height,
         static_cast<int>(format), static_cast<int>(alphaMode));

    r_.EnsurePipelines(format);  // Shared by all targets.

    wgpu::TextureDescriptor depthDescriptor{};
    depthDescriptor.size = {width, height, 1};
    depthDescriptor.format = wgpu::TextureFormat::Depth24Plus;
    depthDescriptor.usage = wgpu::TextureUsage::RenderAttachment;
    depthTexture_ = r_.device_.CreateTexture(&depthDescriptor);
    return true;
}

void RenderTarget::ReleaseSurface()
{
    if (surface_ != nullptr)
    {
        surface_.Unconfigure();
        surface_ = nullptr;
    }
    depthTexture_ = nullptr;
    window_.reset();
}

bool RenderTarget::Render(const EyeViews& eyes, const SceneDraws& scene,
                          std::array<XrCompositionLayerProjectionView, 2>& views)
{
    if (surface_ == nullptr) return false;

    std::vector<uint8_t> uniformData(kUniformBufferSize);
    PackUniforms(eyes, scene, uniformData);
    r_.queue_.WriteBuffer(uniformBuffer_, 0, uniformData.data(), uniformData.size());
    const auto lineCount =
            static_cast<uint32_t>(std::min<size_t>(scene.lines.size(), kMaxLineVertices));
    if (lineCount > 0)
    {
        r_.queue_.WriteBuffer(lineBuffer_, 0, scene.lines.data(), lineCount * sizeof(Vertex));
    }
    const auto drawCount = static_cast<uint32_t>(std::min<size_t>(scene.draws.size(), kMaxDraws));

    wgpu::SurfaceTexture surfaceTexture;
    surface_.GetCurrentTexture(&surfaceTexture);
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
    depthAttachment.view = depthTexture_.CreateView();
    depthAttachment.depthLoadOp = wgpu::LoadOp::Clear;
    depthAttachment.depthStoreOp = wgpu::StoreOp::Discard;
    depthAttachment.depthClearValue = 1.0f;
    wgpu::RenderPassDescriptor passDescriptor{};
    passDescriptor.colorAttachmentCount = 1;
    passDescriptor.colorAttachments = &colorAttachment;
    passDescriptor.depthStencilAttachment = &depthAttachment;

    wgpu::CommandEncoder encoder = r_.device_.CreateCommandEncoder();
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
            const uint32_t offset = UniformOffset(eye, i);
            if (draw.mesh == Draw::Mesh::Lines)
            {
                if (lineCount == 0) continue;
                pass.SetPipeline(r_.linePipeline_);
                pass.SetBindGroup(0, bindGroup_, 1, &offset);
                pass.SetVertexBuffer(0, lineBuffer_);
                pass.Draw(lineCount);
            }
            else
            {
                pass.SetPipeline(r_.litPipeline_);
                pass.SetBindGroup(0, bindGroup_, 1, &offset);
                pass.SetVertexBuffer(0, r_.cubeVertexBuffer_);
                pass.SetIndexBuffer(r_.cubeIndexBuffer_, wgpu::IndexFormat::Uint16);
                pass.DrawIndexed(r_.cubeIndexCount_);
            }
        }
    }
    pass.End();
    wgpu::CommandBuffer commands = encoder.Finish();
    r_.queue_.Submit(1, &commands);
    surface_.Present();

    for (uint32_t eye = 0; eye < 2; ++eye)
    {
        views[eye].subImage.swapchain = swapchain_.get();
        views[eye].subImage.imageRect.offset = {static_cast<int32_t>(eyes[eye].viewportX), 0};
        views[eye].subImage.imageRect.extent = {static_cast<int32_t>(eyes[eye].viewportWidth),
                                                static_cast<int32_t>(eyes[eye].viewportHeight)};
        views[eye].subImage.imageArrayIndex = 0;
    }
    return true;
}

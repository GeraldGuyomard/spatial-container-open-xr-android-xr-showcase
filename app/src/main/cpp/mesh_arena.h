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

// The scene mesh on the GPU: every submesh in one vertex buffer and one index buffer, so the whole
// mesh is one indexed line-list draw. Each submesh has a slot (a vertex range and an index range,
// with spare room to grow in place). A new generation only rewrites the submeshes whose revision
// changed, within a time budget per frame; the rest continues on the next frames.
//
// Unused index space (a slot's tail, a removed submesh's slot, never-used space) holds zero-length
// lines, which draw nothing, so the draw can cover [0, indexCount()) whatever the holes.

#include <webgpu/webgpu_cpp.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "growable_buffer.h"
#include "scene_mesh.h"

class MeshArena
{
public:
    explicit MeshArena(const wgpu::Device& device);

    // Uploads toward `data` for at most `budget` this frame. Render thread only.
    void update(const std::shared_ptr<const SceneMeshData>& data, std::chrono::microseconds budget);

    const wgpu::Buffer& vertexBuffer() const { return _vertices.buffer(); }
    const wgpu::Buffer& indexBuffer() const { return _indices.buffer(); }
    // Indices to draw: one past the last index slot in use.
    uint32_t indexCount() const { return _indexRanges.usedEnd(); }

private:
    class Slot
    {
    public:
        uint64_t revision = 0;
        Range vertices{};
        Range indices{};
    };

    // Starts a new generation: releases the removed submeshes and lists the ones to write.
    void _diff(const SceneMeshData& data);
    // Writes `geometry` into its slot, moving it to a larger one if it doesn't fit.
    void _upload(const SubmeshId& id, const SubmeshGeometry& geometry);
    // Turns a slot's indices into zero-length lines and frees its ranges.
    void _release(const Slot& slot);
    void _fillDegenerate(const Range& indices, uint32_t vertex);
    Range _allocateVertices(uint32_t count);
    Range _allocateIndices(uint32_t count);

    GrowableBuffer<Vertex> _vertices;
    GrowableBuffer<uint32_t> _indices;
    RangeAllocator _vertexRanges;
    RangeAllocator _indexRanges;
    std::map<SubmeshId, Slot> _slots;
    std::vector<uint32_t> _scratch;  // Index staging, reused.

    // Progress toward the newest generation, for the log.
    uint64_t _appliedGeneration = 0;
    uint64_t _pendingGeneration = 0;
    std::vector<std::pair<SubmeshId, std::shared_ptr<const SubmeshGeometry>>> _pending;
    size_t _next = 0;  // Next entry of _pending to write.
    uint32_t _frames = 0;
    uint32_t _removals = 0;
    uint64_t _bytes = 0;
    float _maxFrameMilliseconds = 0.0f;
};

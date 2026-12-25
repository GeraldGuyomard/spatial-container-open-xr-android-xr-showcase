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

#include "mesh_arena.h"

#include <algorithm>

#include "log.h"

namespace
{

constexpr uint32_t kInitialVertices = 128 * 1024;
constexpr uint32_t kInitialIndices = 512 * 1024;

// A slot's size for `count` elements: 25 % spare room so a submesh can grow in place.
uint32_t withHeadroom(uint32_t count, uint32_t minimum)
{
    return std::max(minimum, count + count / 4);
}

}  // namespace

MeshArena::MeshArena(const wgpu::Device& device)
    : _vertices(device, wgpu::BufferUsage::Vertex, kInitialVertices, "scene mesh vertices"),
      _indices(device, wgpu::BufferUsage::Index, kInitialIndices, "scene mesh indices"),
      _vertexRanges(kInitialVertices),
      _indexRanges(kInitialIndices)
{
}

void MeshArena::update(const std::shared_ptr<const SceneMeshData>& data,
                       std::chrono::microseconds budget)
{
    if (data == nullptr || data->generation == _appliedGeneration) return;
    const auto start = std::chrono::steady_clock::now();
    if (data->generation != _pendingGeneration) _diff(*data);
    ++_frames;

    while (_next < _pending.size() && std::chrono::steady_clock::now() - start < budget)
    {
        const auto& [id, geometry] = _pending[_next++];
        _upload(id, *geometry);
    }

    const float milliseconds =
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start)
                    .count();
    _maxFrameMilliseconds = std::max(_maxFrameMilliseconds, milliseconds);
    if (_next < _pending.size()) return;  // The rest on the next frames.
    _appliedGeneration = data->generation;
    LOGI("Mesh generation %llu on the GPU: %zu submeshes written, %u removed, %llu KB in %u "
         "frame(s), at most %.2f ms per frame; %u of %u indices drawn",
         static_cast<unsigned long long>(_appliedGeneration), _pending.size(), _removals,
         static_cast<unsigned long long>(_bytes / 1024), _frames, _maxFrameMilliseconds,
         indexCount(), _indices.capacity());
    _pending.clear();
    _next = 0;
}

void MeshArena::_diff(const SceneMeshData& data)
{
    _pendingGeneration = data.generation;
    _pending.clear();
    _next = 0;
    _frames = _removals = 0;
    _bytes = 0;
    _maxFrameMilliseconds = 0.0f;

    // Both maps are sorted by id: one merged walk, no lookups. A newer generation arriving
    // mid-way is diffed the same way: the submeshes already written have matching revisions.
    auto slot = _slots.begin();
    auto submesh = data.submeshes.begin();
    while (slot != _slots.end() || submesh != data.submeshes.end())
    {
        if (submesh == data.submeshes.end() ||
            (slot != _slots.end() && slot->first < submesh->first))
        {
            // Removed: release first, so its space is free for the uploads.
            _release(slot->second);
            slot = _slots.erase(slot);
            ++_removals;
        }
        else if (slot == _slots.end() || submesh->first < slot->first)
        {
            _pending.emplace_back(submesh->first, submesh->second);  // New.
            ++submesh;
        }
        else
        {
            if (slot->second.revision != submesh->second->revision)
            {
                _pending.emplace_back(submesh->first, submesh->second);  // Changed.
            }
            ++slot;
            ++submesh;
        }
    }
}

void MeshArena::_upload(const SubmeshId& id, const SubmeshGeometry& geometry)
{
    const auto vertexCount = static_cast<uint32_t>(geometry.vertices.size());
    const auto indexCount = static_cast<uint32_t>(geometry.lineIndices.size());

    auto [it, added] = _slots.try_emplace(id);
    Slot& slot = it->second;
    if (!added && (vertexCount > slot.vertices.count || indexCount > slot.indices.count))
    {
        _release(slot);
        added = true;
    }
    if (added)
    {
        slot.vertices = _allocateVertices(withHeadroom(vertexCount, 4));
        // Line lists need pairs.
        const uint32_t indices = withHeadroom(indexCount, 2);
        slot.indices = _allocateIndices(indices + indices % 2);
    }
    slot.revision = geometry.revision;

    _vertices.write(slot.vertices.offset, geometry.vertices);
    // Indices into the shared vertex buffer, then zero-length lines for the rest of the slot.
    const uint32_t base = slot.vertices.offset;
    _scratch.assign(slot.indices.count, base);
    std::transform(geometry.lineIndices.begin(), geometry.lineIndices.end(), _scratch.begin(),
                   [base](uint32_t index)
                   {
                       return base + index;
                   });
    _indices.write(slot.indices.offset, _scratch);
    _bytes += geometry.vertices.size() * sizeof(Vertex) + _scratch.size() * sizeof(uint32_t);
}

void MeshArena::_release(const Slot& slot)
{
    _fillDegenerate(slot.indices, slot.vertices.offset);
    _vertexRanges.free(slot.vertices);
    _indexRanges.free(slot.indices);
}

void MeshArena::_fillDegenerate(const Range& indices, uint32_t vertex)
{
    _scratch.assign(indices.count, vertex);
    _indices.write(indices.offset, _scratch);
    _bytes += _scratch.size() * sizeof(uint32_t);
}

Range MeshArena::_allocateVertices(uint32_t count)
{
    if (const auto range = _vertexRanges.allocate(count)) return *range;
    _vertices.reserve(_vertexRanges.capacity() + count);
    _vertexRanges.grow(_vertices.capacity());
    return _vertexRanges.allocate(count).value();
}

Range MeshArena::_allocateIndices(uint32_t count)
{
    if (const auto range = _indexRanges.allocate(count)) return *range;
    // The new space is zero-filled: zero-length lines, like every other unused index.
    _indices.reserve(_indexRanges.capacity() + count);
    _indexRanges.grow(_indices.capacity());
    return _indexRanges.allocate(count).value();
}

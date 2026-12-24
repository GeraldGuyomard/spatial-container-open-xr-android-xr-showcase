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

// GrowableBuffer<T>: a WebGPU buffer of T elements that grows on demand, keeping its content.
// RangeAllocator: hands out element ranges of a buffer, for callers that pack several objects in
// one buffer. They're independent: a GrowableBuffer works without a RangeAllocator.
//
// Writes go through queue.WriteBuffer, which is ordered on the queue: they're safe on a buffer
// the GPU may still be reading for a frame already submitted. Growing creates a larger buffer,
// copies the old content on the GPU, and drops the old buffer, which WebGPU keeps alive until the
// GPU is done with it. So callers take buffer() each frame: it changes when the buffer grows.

#include <webgpu/webgpu_cpp.h>

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <type_traits>

// The untyped part of GrowableBuffer, in bytes.
class GrowableBufferBytes
{
public:
    GrowableBufferBytes() = default;
    // Adds CopyDst and CopySrc to `usage`. The buffer starts zero-filled, as WebGPU guarantees.
    GrowableBufferBytes(const wgpu::Device& device, wgpu::BufferUsage usage, uint64_t initialBytes,
                        std::string label);

    // Grows first if [offset, offset + size) goes past the capacity. Offset and size must be
    // multiples of 4.
    void write(uint64_t offset, std::span<const std::byte> bytes);
    // Grows to at least `bytes`, and at least twice the current capacity, keeping the content.
    void reserve(uint64_t bytes);

    const wgpu::Buffer& buffer() const { return _buffer; }
    uint64_t capacityBytes() const { return _capacity; }

private:
    wgpu::Device _device;
    wgpu::Queue _queue;
    wgpu::BufferUsage _usage = wgpu::BufferUsage::None;
    std::string _label;
    uint64_t _capacity = 0;
    wgpu::Buffer _buffer;
};

template <typename T>
class GrowableBuffer
{
    static_assert(std::is_trivially_copyable_v<T>, "GrowableBuffer copies elements as bytes");
    static_assert(sizeof(T) % 4 == 0, "WebGPU writes need sizes and offsets in multiples of 4");

public:
    GrowableBuffer() = default;
    GrowableBuffer(const wgpu::Device& device, wgpu::BufferUsage usage, uint32_t initialCapacity,
                   std::string label)
        : _bytes(device, usage, static_cast<uint64_t>(initialCapacity) * sizeof(T),
                 std::move(label))
    {
    }

    // Writes `elements` starting at element `first`, growing first if needed.
    void write(uint32_t first, std::span<const T> elements)
    {
        _bytes.write(static_cast<uint64_t>(first) * sizeof(T), std::as_bytes(elements));
    }
    // Grows to at least `capacity` elements (and at least twice the current capacity).
    void reserve(uint32_t capacity) { _bytes.reserve(static_cast<uint64_t>(capacity) * sizeof(T)); }

    const wgpu::Buffer& buffer() const { return _bytes.buffer(); }
    uint32_t capacity() const { return static_cast<uint32_t>(_bytes.capacityBytes() / sizeof(T)); }

private:
    GrowableBufferBytes _bytes;
};

class Range
{
public:
    uint32_t offset = 0;
    uint32_t count = 0;
    uint32_t end() const { return offset + count; }
};

// First-fit allocation of element ranges in [0, capacity). Freed ranges merge with free
// neighbours.
class RangeAllocator
{
public:
    explicit RangeAllocator(uint32_t capacity = 0);

    // A range of `count` elements, or nothing if no free range is large enough (then grow()).
    std::optional<Range> allocate(uint32_t count);
    void free(Range range);
    // Extends the capacity; the new space is free.
    void grow(uint32_t capacity);

    uint32_t capacity() const { return _capacity; }
    // One past the last element in use: what a draw over every range must cover.
    uint32_t usedEnd() const;

private:
    std::map<uint32_t, uint32_t> _free;  // Offset -> count.
    uint32_t _capacity = 0;
};

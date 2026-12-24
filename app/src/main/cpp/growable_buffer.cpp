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

#include "growable_buffer.h"

#include <algorithm>
#include <iterator>

#include "log.h"

namespace
{

uint64_t alignTo4(uint64_t value)
{
    return (value + 3) & ~uint64_t{3};
}

}  // namespace

GrowableBufferBytes::GrowableBufferBytes(const wgpu::Device& device, wgpu::BufferUsage usage,
                                         uint64_t initialBytes, std::string label)
    : _device(device),
      _queue(device.GetQueue()),
      _usage(usage | wgpu::BufferUsage::CopyDst | wgpu::BufferUsage::CopySrc),
      _label(std::move(label))
{
    _capacity = alignTo4(std::max<uint64_t>(initialBytes, 4));
    wgpu::BufferDescriptor descriptor{};
    descriptor.label = _label.c_str();
    descriptor.usage = _usage;
    descriptor.size = _capacity;
    _buffer = _device.CreateBuffer(&descriptor);
}

void GrowableBufferBytes::write(uint64_t offset, std::span<const std::byte> bytes)
{
    if (bytes.empty()) return;
    if (offset + bytes.size() > _capacity) reserve(offset + bytes.size());
    _queue.WriteBuffer(_buffer, offset, bytes.data(), bytes.size());
}

void GrowableBufferBytes::reserve(uint64_t bytes)
{
    if (bytes <= _capacity) return;
    const uint64_t capacity = alignTo4(std::max(bytes, _capacity * 2));
    wgpu::BufferDescriptor descriptor{};
    descriptor.label = _label.c_str();
    descriptor.usage = _usage;
    descriptor.size = capacity;
    wgpu::Buffer buffer = _device.CreateBuffer(&descriptor);

    // Ordered after every write already queued on the old buffer, and before every later one.
    wgpu::CommandEncoder encoder = _device.CreateCommandEncoder();
    encoder.CopyBufferToBuffer(_buffer, 0, buffer, 0, _capacity);
    const wgpu::CommandBuffer commands = encoder.Finish();
    _queue.Submit(1, &commands);

    LOGI("Buffer %s grown from %llu to %llu KB", _label.c_str(),
         static_cast<unsigned long long>(_capacity / 1024),
         static_cast<unsigned long long>(capacity / 1024));
    _buffer = std::move(buffer);
    _capacity = capacity;
}

RangeAllocator::RangeAllocator(uint32_t capacity)
{
    grow(capacity);
}

std::optional<Range> RangeAllocator::allocate(uint32_t count)
{
    if (count == 0) return Range{};
    for (auto it = _free.begin(); it != _free.end(); ++it)
    {
        if (it->second < count) continue;
        const Range range{it->first, count};
        const uint32_t left = it->second - count;
        _free.erase(it);
        if (left > 0) _free.emplace(range.end(), left);
        return range;
    }
    return std::nullopt;
}

void RangeAllocator::free(Range range)
{
    if (range.count == 0) return;
    auto next = _free.lower_bound(range.offset);
    // Merge with the free range that ends where this one starts.
    if (next != _free.begin())
    {
        auto previous = std::prev(next);
        if (previous->first + previous->second == range.offset)
        {
            range = {previous->first, previous->second + range.count};
            _free.erase(previous);
        }
    }
    // And with the one that starts where it ends.
    if (next != _free.end() && next->first == range.end())
    {
        range.count += next->second;
        _free.erase(next);
    }
    _free.emplace(range.offset, range.count);
}

void RangeAllocator::grow(uint32_t capacity)
{
    if (capacity <= _capacity) return;
    const Range added{_capacity, capacity - _capacity};
    _capacity = capacity;
    free(added);
}

uint32_t RangeAllocator::usedEnd() const
{
    if (_free.empty()) return _capacity;
    const auto& [offset, count] = *_free.rbegin();
    return offset + count == _capacity ? offset : _capacity;
}

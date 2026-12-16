/*
 * PS5MKWii WebGPU layer: buffers (create, map, unmap, destroy) and the first command encoder calls.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Memory, by usage: MapRead buffers in host-visible, preferably cached memory (aurora's readbacks); MapWrite buffers in
 * host-visible memory (its staging uploads); everything else in device-local memory. Host-visible memory stays mapped.
 * WebGPU promises new buffers read as zero: host-visible ones are cleared at once, the others by a fill command that runs
 * ahead of the next submit.
 */
#include "internal.hpp"

#include <algorithm>
#include <cstring>

using namespace ps5wgpu;

namespace
{
VkBufferUsageFlags vk_usage(WGPUBufferUsage usage)
{
    VkBufferUsageFlags flags = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (usage & WGPUBufferUsage_Uniform)
        flags |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (usage & WGPUBufferUsage_Storage)
        flags |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (usage & WGPUBufferUsage_Index)
        flags |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (usage & WGPUBufferUsage_Vertex)
        flags |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (usage & WGPUBufferUsage_Indirect)
        flags |= VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
    return flags;
}

void flush(WGPUDeviceImpl *device, VkDeviceMemory memory)
{
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = memory;
    range.size = VK_WHOLE_SIZE;
    device->vk.vkFlushMappedMemoryRanges(device->device, 1, &range);
}

void invalidate(WGPUDeviceImpl *device, VkDeviceMemory memory)
{
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = memory;
    range.size = VK_WHOLE_SIZE;
    device->vk.vkInvalidateMappedMemoryRanges(device->device, 1, &range);
}
} // namespace

extern "C" WGPUBuffer wgpuDeviceCreateBuffer(WGPUDevice device, WGPUBufferDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    const WGPUBufferUsage usage = descriptor->usage;
    const bool map_read = usage & WGPUBufferUsage_MapRead, map_write = usage & WGPUBufferUsage_MapWrite;
    if ((map_read && map_write) || (descriptor->mappedAtCreation && descriptor->size % 4 != 0) ||
        descriptor->size > device->limits.maxBufferSize)
    {
        device->error(WGPUErrorType_Validation, "CreateBuffer: MapRead with MapWrite, an unaligned mappedAtCreation size, "
                                                "or a size beyond maxBufferSize");
        return nullptr;
    }
    VkMemoryPropertyFlags wanted = 0, preferred = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    if (map_read)
    {
        wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        preferred = VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    }
    else if (map_write)
    {
        wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
        preferred = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    }
    VkBufferMemory made;
    if (!make_buffer(device, descriptor->size, vk_usage(usage), wanted, preferred, made))
    {
        device->error(WGPUErrorType_OutOfMemory, "CreateBuffer: no memory");
        return nullptr;
    }
    auto *b = new WGPUBufferImpl;
    b->device = Ref<WGPUDeviceImpl>(device);
    b->buffer = made.buffer;
    b->memory = made.memory;
    b->mapped = made.mapped;
    b->host_visible = made.host_visible;
    b->host_coherent = made.coherent;
    b->size = descriptor->size;
    b->usage = usage;

    if (b->host_visible)
    {
        std::memset(b->mapped, 0, static_cast<size_t>(std::max<uint64_t>(b->size, 4)));
        if (!b->host_coherent)
            flush(device, b->memory);
    }
    else
    {
        VkCommandBuffer cmd = device->begin_pending();
        full_barrier(device->vk, cmd);
        device->vk.vkCmdFillBuffer(cmd, b->buffer, 0, VK_WHOLE_SIZE, 0);
        b->last_use = device->submitted + 1;
    }

    if (descriptor->mappedAtCreation)
    {
        b->state = WGPUBufferMapState_Mapped;
        b->map_mode = WGPUMapMode_Write;
        b->map_offset = 0;
        b->map_size = b->size;
        if (!b->host_visible)
        {
            // Written by the CPU into a staging buffer, copied on Unmap.
            VkBufferMemory staging;
            if (!make_buffer(device, b->size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                             VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging))
            {
                device->error(WGPUErrorType_OutOfMemory, "CreateBuffer: no memory for mappedAtCreation");
                release(b);
                return nullptr;
            }
            std::memset(staging.mapped, 0, static_cast<size_t>(std::max<uint64_t>(b->size, 4)));
            b->staging = staging.buffer;
            b->staging_memory = staging.memory;
            b->staging_mapped = staging.mapped;
        }
    }
    return b;
}

void WGPUBufferImpl::destroy_now_or_later()
{
    if (destroyed)
        return;
    destroyed = true;
    state = WGPUBufferMapState_Unmapped;
    WGPUDeviceImpl *d = device.get();
    VkBufferMemory own{buffer, memory, mapped, host_visible, host_coherent};
    VkBufferMemory stage{staging, staging_memory, staging_mapped, true, true};
    buffer = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
    mapped = nullptr;
    staging = VK_NULL_HANDLE;
    staging_memory = VK_NULL_HANDLE;
    staging_mapped = nullptr;
    // Released once every submit that used it is done.
    d->bury(last_use, [d, own, stage]() mutable {
        free_buffer(d, own);
        free_buffer(d, stage);
    });
}

WGPUBufferImpl::~WGPUBufferImpl()
{
    std::lock_guard guard(device->lock);
    destroy_now_or_later();
}

extern "C" void wgpuBufferAddRef(WGPUBuffer buffer)
{
    add_ref(buffer);
}
extern "C" void wgpuBufferRelease(WGPUBuffer buffer)
{
    release(buffer);
}

extern "C" void wgpuBufferDestroy(WGPUBuffer buffer)
{
    std::lock_guard guard(buffer->device->lock);
    buffer->destroy_now_or_later();
}

extern "C" uint64_t wgpuBufferGetSize(WGPUBuffer buffer)
{
    return buffer->size;
}
extern "C" WGPUBufferUsage wgpuBufferGetUsage(WGPUBuffer buffer)
{
    return buffer->usage;
}
extern "C" WGPUBufferMapState wgpuBufferGetMapState(WGPUBuffer buffer)
{
    std::lock_guard guard(buffer->device->lock);
    return buffer->state;
}

extern "C" WGPUFuture wgpuBufferMapAsync(WGPUBuffer buffer, WGPUMapMode mode, size_t offset, size_t size,
                                         WGPUBufferMapCallbackInfo callbackInfo)
{
    WGPUDeviceImpl *device = buffer->device.get();
    WGPUInstanceImpl *instance = device->adapter->instance.get();
    std::lock_guard guard(device->lock);
    if (size == WGPU_WHOLE_MAP_SIZE)
        size = offset <= buffer->size ? static_cast<size_t>(buffer->size - offset) : 0;
    const bool valid = !buffer->destroyed && buffer->state == WGPUBufferMapState_Unmapped &&
                       (mode == WGPUMapMode_Read || mode == WGPUMapMode_Write) &&
                       (mode != WGPUMapMode_Read || (buffer->usage & WGPUBufferUsage_MapRead)) &&
                       (mode != WGPUMapMode_Write || (buffer->usage & WGPUBufferUsage_MapWrite)) && offset % 8 == 0 &&
                       size % 4 == 0 && offset <= buffer->size && size <= buffer->size - offset;
    Event event;
    event.mode = callbackInfo.mode;
    if (!valid)
    {
        device->error(WGPUErrorType_Validation, "MapAsync: invalid mode, range or state");
        event.fire = [callbackInfo](bool cancelled) {
            callbackInfo.callback(cancelled ? WGPUMapAsyncStatus_CallbackCancelled : WGPUMapAsyncStatus_Error,
                                  view_of("MapAsync: invalid mode, range or state"), callbackInfo.userdata1,
                                  callbackInfo.userdata2);
        };
        return WGPUFuture{instance->add_event(std::move(event))};
    }
    // Anything the buffer still waits on in the device's own commands goes now, so the map can complete.
    if (buffer->last_use > device->submitted)
        device->submit({});
    buffer->state = WGPUBufferMapState_Pending;
    buffer->map_mode = mode;
    buffer->map_offset = offset;
    buffer->map_size = size;
    const uint64_t generation = ++buffer->map_generation;
    event.device = device;
    event.serial = buffer->last_use;
    Ref<WGPUBufferImpl> keep(buffer);
    event.fire = [keep, callbackInfo, generation](bool cancelled) {
        WGPUBufferImpl *b = keep.get();
        WGPUMapAsyncStatus status = WGPUMapAsyncStatus_Success;
        {
            std::lock_guard guard(b->device->lock);
            if (cancelled)
                status = WGPUMapAsyncStatus_CallbackCancelled;
            else if (b->destroyed || b->map_generation != generation || b->state != WGPUBufferMapState_Pending)
                status = WGPUMapAsyncStatus_Aborted; // unmapped, remapped or destroyed before this map completed
            else
            {
                if (b->map_mode == WGPUMapMode_Read && !b->host_coherent)
                    invalidate(b->device.get(), b->memory);
                b->state = WGPUBufferMapState_Mapped;
            }
        }
        callbackInfo.callback(status, WGPUStringView{nullptr, 0}, callbackInfo.userdata1, callbackInfo.userdata2);
    };
    return WGPUFuture{instance->add_event(std::move(event))};
}

namespace
{
uint8_t *mapped_range(WGPUBufferImpl *b, size_t offset, size_t size, bool writable)
{
    if (b->state != WGPUBufferMapState_Mapped || (writable && b->map_mode != WGPUMapMode_Write))
        return nullptr;
    if (size == WGPU_WHOLE_MAP_SIZE)
        size = offset <= b->map_offset + b->map_size ? static_cast<size_t>(b->map_offset + b->map_size - offset) : 0;
    if (offset % 8 != 0 || size % 4 != 0 || offset < b->map_offset || offset > b->map_offset + b->map_size ||
        size > b->map_offset + b->map_size - offset)
        return nullptr;
    uint8_t *base = b->staging_mapped != nullptr ? b->staging_mapped : b->mapped;
    return base != nullptr ? base + offset : nullptr;
}
} // namespace

extern "C" void *wgpuBufferGetMappedRange(WGPUBuffer buffer, size_t offset, size_t size)
{
    std::lock_guard guard(buffer->device->lock);
    return mapped_range(buffer, offset, size, true);
}

extern "C" void const *wgpuBufferGetConstMappedRange(WGPUBuffer buffer, size_t offset, size_t size)
{
    std::lock_guard guard(buffer->device->lock);
    return mapped_range(buffer, offset, size, false);
}

extern "C" void wgpuBufferUnmap(WGPUBuffer buffer)
{
    WGPUDeviceImpl *device = buffer->device.get();
    std::lock_guard guard(device->lock);
    ++buffer->map_generation; // a map still pending reports Aborted
    if (buffer->state == WGPUBufferMapState_Pending)
    {
        buffer->state = WGPUBufferMapState_Unmapped;
        return;
    }
    if (buffer->state != WGPUBufferMapState_Mapped)
        return;
    buffer->state = WGPUBufferMapState_Unmapped;
    if (buffer->staging != VK_NULL_HANDLE)
    {
        // mappedAtCreation of device-local memory: the CPU's bytes go in with a copy, in queue order.
        VkCommandBuffer cmd = device->begin_pending();
        full_barrier(device->vk, cmd);
        VkBufferCopy copy{0, 0, std::max<uint64_t>(buffer->size, 4)};
        device->vk.vkCmdCopyBuffer(cmd, buffer->staging, buffer->buffer, 1, &copy);
        const uint64_t serial = device->submitted + 1;
        buffer->last_use = serial;
        VkBufferMemory stage{buffer->staging, buffer->staging_memory, buffer->staging_mapped, true, true};
        buffer->staging = VK_NULL_HANDLE;
        buffer->staging_memory = VK_NULL_HANDLE;
        buffer->staging_mapped = nullptr;
        device->bury(serial, [device, stage]() mutable { free_buffer(device, stage); });
    }
    else if (buffer->map_mode == WGPUMapMode_Write && !buffer->host_coherent)
        flush(device, buffer->memory);
}

// ---- command encoder: what aurora's queue idle path and the readbacks need first ----
WGPUCommandEncoderImpl::~WGPUCommandEncoderImpl()
{
    if (cmd != VK_NULL_HANDLE)
    {
        std::lock_guard guard(device->lock);
        device->vk.vkFreeCommandBuffers(device->device, device->pool, 1, &cmd);
    }
}

WGPUCommandBufferImpl::~WGPUCommandBufferImpl()
{
    if (cmd != VK_NULL_HANDLE) // never submitted
    {
        std::lock_guard guard(device->lock);
        device->vk.vkFreeCommandBuffers(device->device, device->pool, 1, &cmd);
    }
}

extern "C" WGPUCommandEncoder wgpuDeviceCreateCommandEncoder(WGPUDevice device, WGPUCommandEncoderDescriptor const *descriptor)
{
    (void)descriptor;
    std::lock_guard guard(device->lock);
    auto *e = new WGPUCommandEncoderImpl;
    e->device = Ref<WGPUDeviceImpl>(device);
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = device->pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    device->vk.vkAllocateCommandBuffers(device->device, &alloc, &e->cmd);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    device->vk.vkBeginCommandBuffer(e->cmd, &begin);
    return e;
}

extern "C" void wgpuCommandEncoderAddRef(WGPUCommandEncoder encoder)
{
    add_ref(encoder);
}
extern "C" void wgpuCommandEncoderRelease(WGPUCommandEncoder encoder)
{
    release(encoder);
}

extern "C" void wgpuCommandEncoderCopyBufferToBuffer(WGPUCommandEncoder encoder, WGPUBuffer source, uint64_t sourceOffset,
                                                     WGPUBuffer destination, uint64_t destinationOffset, uint64_t size)
{
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    if (size == WGPU_WHOLE_SIZE)
        size = sourceOffset <= source->size ? source->size - sourceOffset : 0;
    if (encoder->finished || encoder->in_pass || source->destroyed || destination->destroyed || !(source->usage & WGPUBufferUsage_CopySrc) ||
        !(destination->usage & WGPUBufferUsage_CopyDst) || size % 4 != 0 || sourceOffset % 4 != 0 ||
        destinationOffset % 4 != 0 || sourceOffset > source->size || size > source->size - sourceOffset ||
        destinationOffset > destination->size || size > destination->size - destinationOffset)
    {
        device->error(WGPUErrorType_Validation, "CopyBufferToBuffer: invalid buffers, usage, range or alignment");
        return;
    }
    if (size == 0)
        return;
    full_barrier(device->vk, encoder->cmd);
    VkBufferCopy copy{sourceOffset, destinationOffset, size};
    device->vk.vkCmdCopyBuffer(encoder->cmd, source->buffer, destination->buffer, 1, &copy);
    encoder->buffers.emplace_back(source);
    encoder->buffers.emplace_back(destination);
}

extern "C" WGPUCommandBuffer wgpuCommandEncoderFinish(WGPUCommandEncoder encoder, WGPUCommandBufferDescriptor const *descriptor)
{
    (void)descriptor;
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    auto *c = new WGPUCommandBufferImpl;
    c->device = encoder->device;
    if (encoder->finished)
    {
        device->error(WGPUErrorType_Validation, "CommandEncoder finished twice");
        return c; // an invalid command buffer: submitting it reports an error
    }
    if (encoder->in_pass)
    {
        device->error(WGPUErrorType_Validation, "CommandEncoder finished with a pass still open");
        return c;
    }
    encoder->finished = true;
    // Everything this work wrote is visible to the host and to what comes next.
    full_barrier(device->vk, encoder->cmd);
    host_barrier(device->vk, encoder->cmd);
    device->vk.vkEndCommandBuffer(encoder->cmd);
    c->cmd = encoder->cmd;
    c->buffers = std::move(encoder->buffers);
    c->textures = std::move(encoder->textures);
    c->tracked = std::move(encoder->tracked);
    encoder->cmd = VK_NULL_HANDLE;
    return c;
}

extern "C" void wgpuCommandBufferAddRef(WGPUCommandBuffer commandBuffer)
{
    add_ref(commandBuffer);
}
extern "C" void wgpuCommandBufferRelease(WGPUCommandBuffer commandBuffer)
{
    release(commandBuffer);
}

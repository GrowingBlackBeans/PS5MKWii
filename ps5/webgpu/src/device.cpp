/*
 * PS5MKWii WebGPU layer: device, queue, the timeline, deferred destruction, submits.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "internal.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>

using namespace ps5wgpu;

// ---- the end of the program ----
std::atomic<bool> ps5wgpu::exiting{false};

namespace
{
std::mutex g_live_lock;
std::vector<WGPUDeviceImpl *> &live_devices()
{
    static auto *devices = new std::vector<WGPUDeviceImpl *>; // never destroyed: used while the program ends
    return *devices;
}

// exit() runs this before the destructors of anything that existed when the first device was made: the statics and the
// Vulkan driver's. Devices still alive finish their work; the system takes back the rest.
void on_exit()
{
    std::lock_guard guard(g_live_lock);
    for (WGPUDeviceImpl *d : live_devices())
    {
        std::lock_guard device_guard(d->lock);
        d->vk.vkDeviceWaitIdle(d->device);
    }
    exiting.store(true, std::memory_order_release);
}

void keep_until_exit(WGPUDeviceImpl *device)
{
    static const int registered = std::atexit(on_exit);
    (void)registered;
    std::lock_guard guard(g_live_lock);
    live_devices().push_back(device);
}
} // namespace

// ---- the timeline ----
uint64_t WGPUDeviceImpl::completed()
{
    uint64_t value = 0;
    if (vk.vkGetSemaphoreCounterValue(device, timeline, &value) == VK_SUCCESS)
        completed_cache.store(value, std::memory_order_relaxed);
    return completed_cache.load(std::memory_order_relaxed);
}

bool WGPUDeviceImpl::wait(uint64_t serial, uint64_t timeout_ns)
{
    if (completed() >= serial)
        return true;
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1;
    info.pSemaphores = &timeline;
    info.pValues = &serial;
    return vk.vkWaitSemaphores(device, &info, timeout_ns) == VK_SUCCESS;
}

void WGPUDeviceImpl::bury(uint64_t serial, std::function<void()> destroy)
{
    if (serial <= completed())
        destroy();
    else
        graveyard.emplace_back(serial, std::move(destroy));
}

void WGPUDeviceImpl::collect()
{
    const uint64_t done = completed();
    std::vector<std::function<void()>> now;
    for (auto it = graveyard.begin(); it != graveyard.end();)
        if (it->first <= done)
        {
            now.push_back(std::move(it->second));
            it = graveyard.erase(it);
        }
        else
            ++it;
    for (auto &destroy : now)
        destroy();
}

// ---- the device's own commands, run ahead of the next submit ----
VkCommandBuffer WGPUDeviceImpl::begin_pending()
{
    if (pending != VK_NULL_HANDLE)
        return pending;
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    vk.vkAllocateCommandBuffers(device, &alloc, &pending);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vk.vkBeginCommandBuffer(pending, &begin);
    return pending;
}

void WGPUDeviceImpl::flush_pending(std::vector<VkCommandBuffer> &into)
{
    if (pending == VK_NULL_HANDLE)
        return;
    full_barrier(vk, pending);
    host_barrier(vk, pending);
    vk.vkEndCommandBuffer(pending);
    into.insert(into.begin(), pending);
    pending = VK_NULL_HANDLE;
}

uint64_t WGPUDeviceImpl::submit(std::vector<VkCommandBuffer> buffers, VkSemaphore wait, VkSemaphore signal)
{
    std::vector<VkCommandBuffer> own;
    flush_pending(own);
    buffers.insert(buffers.begin(), own.begin(), own.end());
    const uint64_t serial = submitted + 1;
    const VkSemaphore signals[2] = {timeline, signal};
    const uint64_t signal_values[2] = {serial, 0}; // the binary semaphore's value is ignored
    const uint64_t wait_value = 0;
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkTimelineSemaphoreSubmitInfo timeline_info{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    timeline_info.signalSemaphoreValueCount = signal != VK_NULL_HANDLE ? 2 : 1;
    timeline_info.pSignalSemaphoreValues = signal_values;
    timeline_info.waitSemaphoreValueCount = wait != VK_NULL_HANDLE ? 1 : 0;
    timeline_info.pWaitSemaphoreValues = &wait_value;
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.pNext = &timeline_info;
    info.commandBufferCount = static_cast<uint32_t>(buffers.size());
    info.pCommandBuffers = buffers.data();
    info.signalSemaphoreCount = signal != VK_NULL_HANDLE ? 2 : 1;
    info.pSignalSemaphores = signals;
    info.waitSemaphoreCount = wait != VK_NULL_HANDLE ? 1 : 0;
    info.pWaitSemaphores = &wait;
    info.pWaitDstStageMask = &wait_stage;
    if (vk.vkQueueSubmit(vk_queue, 1, &info, VK_NULL_HANDLE) != VK_SUCCESS)
    {
        error(WGPUErrorType_Internal, "vkQueueSubmit failed");
        return submitted;
    }
    submitted = serial;
    for (VkCommandBuffer cmd : own) // the device's own command buffers go once the GPU is done with them
        bury(serial, [this, cmd] {
            VkCommandBuffer c = cmd;
            vk.vkFreeCommandBuffers(device, pool, 1, &c);
        });
    collect();
    return serial;
}

// ---- memory ----
uint32_t WGPUDeviceImpl::memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred) const
{
    for (int pass = 0; pass < 2; ++pass)
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        {
            if (!(allowed & (1u << i)))
                continue;
            const VkMemoryPropertyFlags flags = memory.memoryTypes[i].propertyFlags;
            const VkMemoryPropertyFlags need = pass == 0 ? (wanted | preferred) : wanted;
            if ((flags & need) == need)
                return i;
        }
    return UINT32_MAX;
}

bool ps5wgpu::make_buffer(WGPUDeviceImpl *device, uint64_t size, VkBufferUsageFlags usage, VkMemoryPropertyFlags wanted,
                          VkMemoryPropertyFlags preferred, VkBufferMemory &out)
{
    const Vk &vk = device->vk;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = std::max<uint64_t>(size, 4);
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vk.vkCreateBuffer(device->device, &info, nullptr, &out.buffer) != VK_SUCCESS)
        return false;
    VkMemoryRequirements req{};
    vk.vkGetBufferMemoryRequirements(device->device, out.buffer, &req);
    const uint32_t type = device->memory_type(req.memoryTypeBits, wanted, preferred);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    if (type == UINT32_MAX || vk.vkAllocateMemory(device->device, &alloc, nullptr, &out.memory) != VK_SUCCESS)
    {
        vk.vkDestroyBuffer(device->device, out.buffer, nullptr);
        out = VkBufferMemory{};
        return false;
    }
    vk.vkBindBufferMemory(device->device, out.buffer, out.memory, 0);
    const VkMemoryPropertyFlags flags = device->memory.memoryTypes[type].propertyFlags;
    out.host_visible = (flags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    out.coherent = (flags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    if (out.host_visible)
    {
        void *p = nullptr;
        vk.vkMapMemory(device->device, out.memory, 0, VK_WHOLE_SIZE, 0, &p);
        out.mapped = static_cast<uint8_t *>(p);
    }
    return true;
}

void ps5wgpu::free_buffer(WGPUDeviceImpl *device, VkBufferMemory &buffer)
{
    if (buffer.buffer != VK_NULL_HANDLE)
        device->vk.vkDestroyBuffer(device->device, buffer.buffer, nullptr);
    if (buffer.memory != VK_NULL_HANDLE)
        device->vk.vkFreeMemory(device->device, buffer.memory, nullptr); // unmaps too
    buffer = VkBufferMemory{};
}

// ---- messages ----
void WGPUDeviceImpl::log(WGPULoggingType type, const std::string &message)
{
    if (logging.callback != nullptr)
        logging.callback(type, view_of(message), logging.userdata1, logging.userdata2);
}

void WGPUDeviceImpl::error(WGPUErrorType type, const std::string &message)
{
    if (uncaptured.callback != nullptr)
    {
        WGPUDevice self = this;
        uncaptured.callback(&self, type, view_of(message), uncaptured.userdata1, uncaptured.userdata2);
    }
    else
        log(WGPULoggingType_Error, message);
}

// ---- creation ----
namespace
{
bool limits_fit(const WGPULimits &want, const WGPULimits &have, std::string &which)
{
    // "max" limits may be asked up to the adapter's; alignments ("min") down to it; undefined means the default.
#define PS5WGPU_MAX(field, undefined)                                                                                 \
    if (want.field != undefined && want.field > have.field)                                                           \
    {                                                                                                                 \
        which = #field;                                                                                               \
        return false;                                                                                                 \
    }
#define PS5WGPU_MIN(field)                                                                                            \
    if (want.field != WGPU_LIMIT_U32_UNDEFINED && want.field != 0 && want.field < have.field)                         \
    {                                                                                                                 \
        which = #field;                                                                                               \
        return false;                                                                                                 \
    }
    PS5WGPU_MAX(maxTextureDimension1D, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxTextureDimension2D, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxTextureDimension3D, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxTextureArrayLayers, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxBindGroups, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxStorageBuffersPerShaderStage, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxUniformBufferBindingSize, WGPU_LIMIT_U64_UNDEFINED)
    PS5WGPU_MAX(maxStorageBufferBindingSize, WGPU_LIMIT_U64_UNDEFINED)
    PS5WGPU_MAX(maxBufferSize, WGPU_LIMIT_U64_UNDEFINED)
    PS5WGPU_MAX(maxImmediateSize, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MAX(maxColorAttachments, WGPU_LIMIT_U32_UNDEFINED)
    PS5WGPU_MIN(minUniformBufferOffsetAlignment)
    PS5WGPU_MIN(minStorageBufferOffsetAlignment)
#undef PS5WGPU_MAX
#undef PS5WGPU_MIN
    return true;
}

// The device's limits: the adapter's, with the alignments the caller asked for (aurora asks for coarser ones).
WGPULimits device_limits(const WGPULimits &adapter, const WGPULimits *want)
{
    WGPULimits l = adapter;
    l.nextInChain = nullptr;
    if (want != nullptr)
    {
        if (want->minUniformBufferOffsetAlignment != WGPU_LIMIT_U32_UNDEFINED && want->minUniformBufferOffsetAlignment != 0)
            l.minUniformBufferOffsetAlignment = want->minUniformBufferOffsetAlignment;
        if (want->minStorageBufferOffsetAlignment != WGPU_LIMIT_U32_UNDEFINED && want->minStorageBufferOffsetAlignment != 0)
            l.minStorageBufferOffsetAlignment = want->minStorageBufferOffsetAlignment;
    }
    return l;
}

WGPUDeviceImpl *create_device(WGPUAdapterImpl *adapter, const WGPUDeviceDescriptor *descriptor, std::string &why)
{
    const Vk &ivk = adapter->instance->vk;
    std::vector<WGPUFeatureName> features;
    if (descriptor != nullptr)
        for (size_t i = 0; i < descriptor->requiredFeatureCount; ++i)
        {
            const WGPUFeatureName f = descriptor->requiredFeatures[i];
            if (std::find(adapter->supported.begin(), adapter->supported.end(), f) == adapter->supported.end())
            {
                why = "feature " + std::to_string(static_cast<unsigned>(f)) + " is not supported";
                return nullptr;
            }
            features.push_back(f);
        }
    if (descriptor != nullptr && descriptor->requiredLimits != nullptr &&
        !limits_fit(*descriptor->requiredLimits, adapter->limits, why))
    {
        why = "limit " + why + " is beyond the adapter's";
        return nullptr;
    }
    const auto has = [&](WGPUFeatureName f) { return std::find(features.begin(), features.end(), f) != features.end(); };

    VkPhysicalDeviceFeatures enable{};
    enable.dualSrcBlend = has(WGPUFeatureName_DualSourceBlending) ? VK_TRUE : VK_FALSE;
    enable.textureCompressionBC = has(WGPUFeatureName_TextureCompressionBC) ? VK_TRUE : VK_FALSE;
    enable.independentBlend = adapter->features.independentBlend;
    enable.fillModeNonSolid = adapter->features.fillModeNonSolid;
    enable.samplerAnisotropy = adapter->features.samplerAnisotropy;
    enable.depthClamp = adapter->features.depthClamp;         // unclippedDepth
    enable.depthBiasClamp = adapter->features.depthBiasClamp; // depthBiasClamp other than 0
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    v13.dynamicRendering = VK_TRUE;
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    v12.timelineSemaphore = VK_TRUE;
    v12.pNext = &v13;
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    f2.pNext = &v12;
    f2.features = enable;

    uint32_t count = 0;
    ivk.vkEnumerateDeviceExtensionProperties(adapter->physical, nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    ivk.vkEnumerateDeviceExtensionProperties(adapter->physical, nullptr, &count, available.data());
    std::vector<const char *> extensions;
    for (const auto &e : available)
        if (std::strcmp(e.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0)
            extensions.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = adapter->queue_family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &f2;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();

    auto *d = new WGPUDeviceImpl;
    d->adapter = Ref<WGPUAdapterImpl>(adapter);
    d->vk = ivk;
    if (ivk.vkCreateDevice(adapter->physical, &info, nullptr, &d->device) != VK_SUCCESS)
    {
        why = "vkCreateDevice failed";
        d->device = VK_NULL_HANDLE;
        release(d);
        return nullptr;
    }
    load_device(d->vk, d->device);
    d->queue_family = adapter->queue_family;
    d->vk.vkGetDeviceQueue(d->device, d->queue_family, 0, &d->vk_queue);
    ivk.vkGetPhysicalDeviceMemoryProperties(adapter->physical, &d->memory);
    d->features = features;
    d->limits = device_limits(adapter->limits, descriptor != nullptr ? descriptor->requiredLimits : nullptr);

    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sem.pNext = &type;
    d->vk.vkCreateSemaphore(d->device, &sem, nullptr, &d->timeline);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = d->queue_family;
    d->vk.vkCreateCommandPool(d->device, &pool, nullptr, &d->pool);

    if (descriptor != nullptr)
    {
        d->uncaptured = descriptor->uncapturedErrorCallbackInfo;
        d->lost = descriptor->deviceLostCallbackInfo;
        for (const WGPUChainedStruct *c = descriptor->nextInChain; c != nullptr; c = c->next)
            if (c->sType == WGPUSType_DawnCacheDeviceDescriptor)
            {
                const auto *cache = reinterpret_cast<const WGPUDawnCacheDeviceDescriptor *>(c);
                d->cache_load = cache->dawnLoadCacheDataCallbackInfo;
                d->cache_store = cache->dawnStoreCacheDataCallbackInfo;
            }
    }
    {
        std::lock_guard guard(adapter->instance->events_lock);
        adapter->instance->devices.push_back(d);
    }
    keep_until_exit(d);
    return d;
}
} // namespace

WGPUDeviceImpl::~WGPUDeviceImpl()
{
    {
        std::lock_guard guard(g_live_lock);
        std::erase(live_devices(), this);
    }
    WGPUInstanceImpl *instance = adapter ? adapter->instance.get() : nullptr;
    std::vector<std::function<void(bool)>> cancelled;
    if (instance != nullptr)
    {
        std::lock_guard guard(instance->events_lock);
        instance->devices.erase(std::remove(instance->devices.begin(), instance->devices.end(), this),
                                instance->devices.end());
        for (auto &[id, event] : instance->events)
            if (!event.done && event.device == this)
            {
                event.done = true;
                cancelled.push_back(std::move(event.fire));
            }
    }
    for (auto &fire : cancelled)
        if (fire)
            fire(true);
    if (device == VK_NULL_HANDLE)
        return;
    vk.vkDeviceWaitIdle(device);
    if (pending != VK_NULL_HANDLE)
        vk.vkFreeCommandBuffers(device, pool, 1, &pending);
    for (auto &[serial, destroy] : graveyard)
        destroy();
    graveyard.clear();
    if (lost.callback != nullptr) // a device that goes away is "lost" with reason Destroyed, as in Dawn
    {
        WGPUDevice self = this;
        lost.callback(&self, WGPUDeviceLostReason_Destroyed, view_of("device destroyed"), lost.userdata1, lost.userdata2);
    }
    for (auto &[key, sampler] : samplers)
        vk.vkDestroySampler(device, sampler, nullptr);
    for (VkDescriptorPool p : descriptor_pools)
        vk.vkDestroyDescriptorPool(device, p, nullptr);
    vk.vkDestroyCommandPool(device, pool, nullptr);
    vk.vkDestroySemaphore(device, timeline, nullptr);
    vk.vkDestroyDevice(device, nullptr);
}

extern "C" WGPUFuture wgpuAdapterRequestDevice(WGPUAdapter adapter, WGPUDeviceDescriptor const *descriptor,
                                               WGPURequestDeviceCallbackInfo callbackInfo)
{
    std::string why;
    WGPUDeviceImpl *device = create_device(adapter, descriptor, why);
    Event event;
    event.mode = callbackInfo.mode;
    event.fire = [device, why, callbackInfo](bool cancelled) {
        if (cancelled)
        {
            callbackInfo.callback(WGPURequestDeviceStatus_CallbackCancelled, nullptr, view_of("cancelled"),
                                  callbackInfo.userdata1, callbackInfo.userdata2);
            release(device);
        }
        else if (device != nullptr)
            callbackInfo.callback(WGPURequestDeviceStatus_Success, device, WGPUStringView{nullptr, 0},
                                  callbackInfo.userdata1, callbackInfo.userdata2);
        else
            callbackInfo.callback(WGPURequestDeviceStatus_Error, nullptr, view_of(why), callbackInfo.userdata1,
                                  callbackInfo.userdata2);
    };
    return WGPUFuture{adapter->instance->add_event(std::move(event))};
}

extern "C" void wgpuDeviceAddRef(WGPUDevice device)
{
    add_ref(device);
}
extern "C" void wgpuDeviceRelease(WGPUDevice device)
{
    release(device);
}

extern "C" WGPUStatus wgpuDeviceGetLimits(WGPUDevice device, WGPULimits *limits)
{
    if (limits == nullptr)
        return WGPUStatus_Error;
    WGPUChainedStruct *next = limits->nextInChain;
    *limits = device->limits;
    limits->nextInChain = next;
    return WGPUStatus_Success;
}

extern "C" void wgpuDeviceSetLoggingCallback(WGPUDevice device, WGPULoggingCallbackInfo callbackInfo)
{
    std::lock_guard guard(device->lock);
    device->logging = callbackInfo;
}

extern "C" void wgpuDeviceTick(WGPUDevice device)
{
    {
        std::lock_guard guard(device->lock);
        device->collect();
    }
    device->adapter->instance->fire_due(false);
}

// ---- queue ----
WGPUQueueImpl::~WGPUQueueImpl()
{
    if (device)
    {
        std::lock_guard guard(device->lock);
        if (device->queue == this)
            device->queue = nullptr;
    }
}

extern "C" WGPUQueue wgpuDeviceGetQueue(WGPUDevice device)
{
    std::lock_guard guard(device->lock);
    if (device->queue == nullptr || device->queue->refs.load() == 0)
    {
        auto *queue = new WGPUQueueImpl;
        queue->device = Ref<WGPUDeviceImpl>(device);
        device->queue = queue;
        return queue; // the caller's reference
    }
    return add_ref(device->queue);
}

extern "C" void wgpuQueueAddRef(WGPUQueue queue)
{
    add_ref(queue);
}
extern "C" void wgpuQueueRelease(WGPUQueue queue)
{
    release(queue);
}

extern "C" void wgpuQueueSubmit(WGPUQueue queue, size_t commandCount, WGPUCommandBuffer const *commands)
{
    WGPUDeviceImpl *device = queue->device.get();
    {
        std::lock_guard guard(device->lock);
        std::vector<VkCommandBuffer> buffers;
        for (size_t i = 0; i < commandCount; ++i)
        {
            WGPUCommandBufferImpl *c = commands[i];
            if (c == nullptr || c->submitted || c->cmd == VK_NULL_HANDLE)
            {
                device->error(WGPUErrorType_Validation, "a command buffer was submitted twice or is invalid");
                return;
            }
            buffers.push_back(c->cmd);
        }
        const uint64_t serial = device->submit(buffers);
        for (size_t i = 0; i < commandCount; ++i)
        {
            WGPUCommandBufferImpl *c = commands[i];
            c->submitted = true;
            for (auto &b : c->buffers)
                b->last_use = serial;
            for (auto &t : c->textures)
                t->last_use = serial;
            for (auto &o : c->tracked)
                o->mark_used(serial);
            VkCommandBuffer cmd = c->cmd;
            c->cmd = VK_NULL_HANDLE; // freed by the device once the GPU is done with it
            device->bury(serial, [device, cmd] {
                VkCommandBuffer done = cmd;
                device->vk.vkFreeCommandBuffers(device->device, device->pool, 1, &done);
            });
        }
    }
    device->adapter->instance->fire_due(false);
}

extern "C" WGPUFuture wgpuQueueOnSubmittedWorkDone(WGPUQueue queue, WGPUQueueWorkDoneCallbackInfo callbackInfo)
{
    WGPUDeviceImpl *device = queue->device.get();
    uint64_t serial = 0;
    {
        std::lock_guard guard(device->lock);
        // Writes already queued (WriteBuffer) count as submitted work: send them now so the GPU can finish them.
        if (device->pending != VK_NULL_HANDLE)
            device->submit({});
        serial = device->submitted;
    }
    Event event;
    event.mode = callbackInfo.mode;
    event.device = device;
    event.serial = serial;
    event.fire = [callbackInfo](bool cancelled) {
        callbackInfo.callback(cancelled ? WGPUQueueWorkDoneStatus_CallbackCancelled : WGPUQueueWorkDoneStatus_Success,
                              WGPUStringView{nullptr, 0}, callbackInfo.userdata1, callbackInfo.userdata2);
    };
    return WGPUFuture{device->adapter->instance->add_event(std::move(event))};
}

extern "C" void wgpuQueueWriteBuffer(WGPUQueue queue, WGPUBuffer buffer, uint64_t bufferOffset, void const *data,
                                     size_t size)
{
    WGPUDeviceImpl *device = queue->device.get();
    std::lock_guard guard(device->lock);
    if (buffer == nullptr || buffer->destroyed || !(buffer->usage & WGPUBufferUsage_CopyDst) || bufferOffset % 4 != 0 ||
        size % 4 != 0 || bufferOffset > buffer->size || size > buffer->size - bufferOffset ||
        buffer->state != WGPUBufferMapState_Unmapped)
    {
        device->error(WGPUErrorType_Validation, "WriteBuffer: invalid buffer, range or alignment, or buffer mapped");
        return;
    }
    if (size == 0)
        return;
    // Staged and copied in queue order, ahead of the next submit, as WebGPU orders writes.
    VkBufferMemory staging;
    if (!make_buffer(device, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging))
    {
        device->error(WGPUErrorType_OutOfMemory, "WriteBuffer: no memory for staging");
        return;
    }
    std::memcpy(staging.mapped, data, size);
    if (!staging.coherent)
    {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = staging.memory;
        range.size = VK_WHOLE_SIZE;
        device->vk.vkFlushMappedMemoryRanges(device->device, 1, &range);
    }
    VkCommandBuffer cmd = device->begin_pending();
    full_barrier(device->vk, cmd);
    VkBufferCopy copy{0, bufferOffset, size};
    device->vk.vkCmdCopyBuffer(cmd, staging.buffer, buffer->buffer, 1, &copy);
    const uint64_t serial = device->submitted + 1; // the submit that carries the pending commands
    buffer->last_use = serial;
    device->bury(serial, [device, staging]() mutable { free_buffer(device, staging); });
}

// Not called by aurora; kept beside the adapter's, as the checks ask the device what it enabled.
extern "C" WGPUBool wgpuDeviceHasFeature(WGPUDevice device, WGPUFeatureName feature)
{
    return std::find(device->features.begin(), device->features.end(), feature) != device->features.end();
}

extern "C" void wgpuDeviceGetFeatures(WGPUDevice device, WGPUSupportedFeatures *features)
{
    auto *copy = static_cast<WGPUFeatureName *>(std::malloc(sizeof(WGPUFeatureName) * device->features.size()));
    std::copy(device->features.begin(), device->features.end(), copy);
    features->featureCount = device->features.size();
    features->features = copy;
}

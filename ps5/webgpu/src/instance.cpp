/*
 * PS5MKWii WebGPU layer: instance, adapter, futures (WaitAny, ProcessEvents).
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "internal.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <cstring>

using namespace ps5wgpu;

// ---- events ----
uint64_t WGPUInstanceImpl::add_event(Event event)
{
    std::lock_guard guard(events_lock);
    const uint64_t id = next_future++;
    events.emplace(id, std::move(event));
    return id;
}

unsigned WGPUInstanceImpl::fire_due(bool in_wait_any, const std::vector<uint64_t> *only)
{
    // Collect under the lock, fire outside it: a callback may call back into the API.
    std::vector<std::function<void(bool)>> due;
    {
        std::lock_guard guard(events_lock);
        for (auto &[id, event] : events)
        {
            if (event.done)
                continue;
            const bool listed = only != nullptr && std::find(only->begin(), only->end(), id) != only->end();
            bool allowed = event.mode == WGPUCallbackMode_AllowSpontaneous ||
                           event.mode == WGPUCallbackMode_AllowProcessEvents;
            if (in_wait_any)
                allowed = allowed || listed; // WaitAny fires what it waits on, whatever the mode
            if (!allowed)
                continue;
            if (event.device != nullptr && event.device->completed() < event.serial)
                continue;
            event.done = true;
            due.push_back(std::move(event.fire));
        }
        // Keep finished events a while so a later WaitAny on them reports them complete; drop the oldest beyond that.
        while (events.size() > 4096 && events.begin()->second.done)
            events.erase(events.begin());
    }
    for (auto &fire : due)
        if (fire)
            fire(false);
    return static_cast<unsigned>(due.size());
}

WGPUInstanceImpl::~WGPUInstanceImpl()
{
    // Pending events can no longer complete.
    std::map<uint64_t, Event> left;
    {
        std::lock_guard guard(events_lock);
        left.swap(events);
    }
    for (auto &[id, event] : left)
        if (!event.done && event.fire)
            event.fire(true);
    if (instance != VK_NULL_HANDLE && vk.vkDestroyInstance != nullptr)
        vk.vkDestroyInstance(instance, nullptr);
}

// ---- instance ----
extern "C" WGPUInstance wgpuCreateInstance(WGPUInstanceDescriptor const *descriptor)
{
    (void)descriptor; // TimedWaitAny, the one instance feature aurora asks for, is always there
    auto *self = new WGPUInstanceImpl;
    if (!load_global(self->vk))
    {
        delete self;
        return nullptr;
    }
    uint32_t version = VK_API_VERSION_1_0;
    if (self->vk.vkEnumerateInstanceVersion != nullptr)
        self->vk.vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_2)
    {
        delete self; // timeline semaphores are core from Vulkan 1.2
        return nullptr;
    }

    // Surface extensions when the platform has them: VK_KHR_display on the PS5; headless surfaces for the build machine's
    // presentation checks.
    uint32_t count = 0;
    self->vk.vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    std::vector<VkExtensionProperties> available(count);
    self->vk.vkEnumerateInstanceExtensionProperties(nullptr, &count, available.data());
    std::vector<const char *> enabled;
    for (const char *wanted : {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME, VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME})
        for (const auto &e : available)
            if (std::strcmp(e.extensionName, wanted) == 0)
                enabled.push_back(wanted);

    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "PS5MKWii";
    app.pEngineName = "ps5wgpu";
    app.apiVersion = version >= VK_API_VERSION_1_3 ? VK_API_VERSION_1_3 : VK_API_VERSION_1_2;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    info.ppEnabledExtensionNames = enabled.data();
    if (self->vk.vkCreateInstance(&info, nullptr, &self->instance) != VK_SUCCESS)
    {
        delete self;
        return nullptr;
    }
    load_instance(self->vk, self->instance);
    return self;
}

extern "C" void wgpuInstanceAddRef(WGPUInstance instance)
{
    add_ref(instance);
}
extern "C" void wgpuInstanceRelease(WGPUInstance instance)
{
    release(instance);
}

extern "C" void wgpuInstanceProcessEvents(WGPUInstance instance)
{
    std::vector<WGPUDeviceImpl *> devices;
    {
        std::lock_guard guard(instance->events_lock);
        devices = instance->devices;
    }
    for (WGPUDeviceImpl *device : devices)
    {
        std::lock_guard guard(device->lock);
        device->collect();
    }
    instance->fire_due(false);
}

extern "C" WGPUWaitStatus wgpuInstanceWaitAny(WGPUInstance instance, size_t futureCount, WGPUFutureWaitInfo *futures,
                                             uint64_t timeoutNS)
{
    if (futureCount == 0)
        return WGPUWaitStatus_Success;
    if (futures == nullptr)
        return WGPUWaitStatus_Error;
    std::vector<uint64_t> ids;
    for (size_t i = 0; i < futureCount; ++i)
        ids.push_back(futures[i].future.id);
    // "Wait for ever" (UINT64_MAX) must not wrap round into the past: anything beyond a century is a century.
    constexpr uint64_t century = 100ull * 365 * 24 * 3600 * 1'000'000'000;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(std::min(timeoutNS, century));
    for (;;)
    {
        instance->fire_due(true, &ids);
        bool any = false;
        WGPUDeviceImpl *wait_device = nullptr;
        uint64_t wait_serial = UINT64_MAX;
        {
            std::lock_guard guard(instance->events_lock);
            for (size_t i = 0; i < futureCount; ++i)
            {
                auto it = instance->events.find(ids[i]);
                // A future the instance no longer keeps finished long ago.
                const bool done = it == instance->events.end() || it->second.done;
                futures[i].completed = done ? 1 : 0;
                any = any || done;
                if (!done && it->second.device != nullptr && it->second.serial < wait_serial)
                {
                    wait_serial = it->second.serial;
                    wait_device = it->second.device;
                }
            }
        }
        if (any)
            return WGPUWaitStatus_Success;
        const auto now = std::chrono::steady_clock::now();
        if (timeoutNS == 0 || now >= deadline)
            return WGPUWaitStatus_TimedOut;
        const uint64_t left = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - now).count());
        if (wait_device != nullptr)
            wait_device->wait(wait_serial, left);
        else
            return WGPUWaitStatus_TimedOut; // nothing on the GPU will complete what is left
    }
}

// ---- adapter ----
namespace
{
uint32_t clamp32(uint64_t value)
{
    return value > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(value);
}

void fill_limits(WGPULimits &l, const VkPhysicalDeviceLimits &v)
{
    WGPUChainedStruct *next = l.nextInChain;
    l = WGPULimits{};
    l.nextInChain = next;
    l.maxTextureDimension1D = v.maxImageDimension1D;
    l.maxTextureDimension2D = v.maxImageDimension2D;
    l.maxTextureDimension3D = v.maxImageDimension3D;
    l.maxTextureArrayLayers = v.maxImageArrayLayers;
    l.maxBindGroups = std::min<uint32_t>(v.maxBoundDescriptorSets, 4);
    l.maxBindGroupsPlusVertexBuffers = 24;
    l.maxBindingsPerBindGroup = 1000;
    l.maxDynamicUniformBuffersPerPipelineLayout = v.maxDescriptorSetUniformBuffersDynamic;
    l.maxDynamicStorageBuffersPerPipelineLayout = v.maxDescriptorSetStorageBuffersDynamic;
    l.maxSampledTexturesPerShaderStage = v.maxPerStageDescriptorSampledImages;
    l.maxSamplersPerShaderStage = v.maxPerStageDescriptorSamplers;
    l.maxStorageBuffersPerShaderStage = v.maxPerStageDescriptorStorageBuffers;
    l.maxStorageTexturesPerShaderStage = v.maxPerStageDescriptorStorageImages;
    l.maxUniformBuffersPerShaderStage = v.maxPerStageDescriptorUniformBuffers;
    l.maxUniformBufferBindingSize = v.maxUniformBufferRange;
    l.maxStorageBufferBindingSize = v.maxStorageBufferRange;
    l.minUniformBufferOffsetAlignment = clamp32(v.minUniformBufferOffsetAlignment);
    l.minStorageBufferOffsetAlignment = clamp32(v.minStorageBufferOffsetAlignment);
    l.maxVertexBuffers = std::min<uint32_t>(v.maxVertexInputBindings, 16);
    l.maxBufferSize = std::max<uint64_t>(v.maxStorageBufferRange, 256ull << 20);
    l.maxVertexAttributes = std::min<uint32_t>(v.maxVertexInputAttributes, 30);
    l.maxVertexBufferArrayStride = std::min<uint32_t>(v.maxVertexInputBindingStride, 2048);
    l.maxInterStageShaderVariables = std::min<uint32_t>(v.maxVertexOutputComponents / 4, 28);
    l.maxColorAttachments = std::min<uint32_t>(v.maxColorAttachments, 8);
    l.maxColorAttachmentBytesPerSample = 64;
    l.maxComputeWorkgroupStorageSize = v.maxComputeSharedMemorySize;
    l.maxComputeInvocationsPerWorkgroup = v.maxComputeWorkGroupInvocations;
    l.maxComputeWorkgroupSizeX = v.maxComputeWorkGroupSize[0];
    l.maxComputeWorkgroupSizeY = v.maxComputeWorkGroupSize[1];
    l.maxComputeWorkgroupSizeZ = v.maxComputeWorkGroupSize[2];
    l.maxComputeWorkgroupsPerDimension =
        std::min({v.maxComputeWorkGroupCount[0], v.maxComputeWorkGroupCount[1], v.maxComputeWorkGroupCount[2]});
    l.maxImmediateSize = v.maxPushConstantsSize; // immediates are push constants
}

int device_rank(VkPhysicalDeviceType type)
{
    switch (type)
    {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        return 0;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        return 1;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
        return 2;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        return 3;
    default:
        return 4;
    }
}
} // namespace

extern "C" WGPUFuture wgpuInstanceRequestAdapter(WGPUInstance instance, WGPURequestAdapterOptions const *options,
                                                 WGPURequestAdapterCallbackInfo callbackInfo)
{
    (void)options; // one GPU; the surface is the display either way
    const Vk &vk = instance->vk;
    uint32_t count = 0;
    vk.vkEnumeratePhysicalDevices(instance->instance, &count, nullptr);
    std::vector<VkPhysicalDevice> physicals(count);
    vk.vkEnumeratePhysicalDevices(instance->instance, &count, physicals.data());

    WGPUAdapterImpl *best = nullptr;
    for (VkPhysicalDevice physical : physicals)
    {
        auto *a = new WGPUAdapterImpl;
        a->instance = Ref<WGPUInstanceImpl>(instance);
        a->physical = physical;
        vk.vkGetPhysicalDeviceProperties(physical, &a->properties);
        VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        const bool is13 = a->properties.apiVersion >= VK_API_VERSION_1_3;
        v12.pNext = is13 ? &v13 : nullptr;
        f2.pNext = &v12;
        vk.vkGetPhysicalDeviceFeatures2(physical, &f2);
        a->features = f2.features;
        a->timeline_semaphores = v12.timelineSemaphore == VK_TRUE;
        a->dynamic_rendering = is13 && v13.dynamicRendering == VK_TRUE;
        uint32_t families = 0;
        vk.vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
        std::vector<VkQueueFamilyProperties> props(families);
        vk.vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, props.data());
        for (uint32_t i = 0; i < families; ++i)
            if ((props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (props[i].queueFlags & VK_QUEUE_COMPUTE_BIT))
            {
                a->queue_family = i;
                break;
            }
        // Vulkan 1.3's dynamic rendering: WebGPU render passes map onto it directly (RADV on the PS5 has Vulkan 1.4).
        if (a->queue_family == UINT32_MAX || !a->timeline_semaphores || !a->dynamic_rendering)
        {
            release(a);
            continue;
        }
        // What aurora asks about. ASTC and ETC2 (PC texture packs) are left out on AMD, and aurora falls back.
        a->supported = {WGPUFeatureName_CoreFeaturesAndLimits, WGPUFeatureName_TextureComponentSwizzle,
                        WGPUFeatureName_ImplicitDeviceSynchronization};
        if (a->features.textureCompressionBC)
            a->supported.push_back(WGPUFeatureName_TextureCompressionBC);
        if (a->features.dualSrcBlend)
            a->supported.push_back(WGPUFeatureName_DualSourceBlending);
        fill_limits(a->limits, a->properties.limits);
        if (best == nullptr || device_rank(a->properties.deviceType) < device_rank(best->properties.deviceType))
        {
            release(best);
            best = a;
        }
        else
            release(a);
    }

    Event event;
    event.mode = callbackInfo.mode;
    event.fire = [best, callbackInfo](bool cancelled) {
        if (cancelled)
        {
            callbackInfo.callback(WGPURequestAdapterStatus_CallbackCancelled, nullptr, view_of("cancelled"),
                                  callbackInfo.userdata1, callbackInfo.userdata2);
            release(best);
            return;
        }
        // The callback receives the reference this request created.
        if (best != nullptr)
            callbackInfo.callback(WGPURequestAdapterStatus_Success, best, WGPUStringView{nullptr, 0},
                                  callbackInfo.userdata1, callbackInfo.userdata2);
        else
            callbackInfo.callback(WGPURequestAdapterStatus_Unavailable, nullptr,
                                  view_of("no Vulkan 1.2 GPU with timeline semaphores and a graphics+compute queue"),
                                  callbackInfo.userdata1, callbackInfo.userdata2);
    };
    return WGPUFuture{instance->add_event(std::move(event))};
}

extern "C" void wgpuAdapterAddRef(WGPUAdapter adapter)
{
    add_ref(adapter);
}
extern "C" void wgpuAdapterRelease(WGPUAdapter adapter)
{
    release(adapter);
}

extern "C" WGPUStatus wgpuAdapterGetInfo(WGPUAdapter adapter, WGPUAdapterInfo *info)
{
    if (info == nullptr)
        return WGPUStatus_Error;
    WGPUChainedStruct *next = info->nextInChain;
    *info = WGPUAdapterInfo{};
    info->nextInChain = next;
    // Owned copies, freed by wgpuAdapterInfoFreeMembers.
    const auto copy = [](const std::string &text) {
        char *owned = static_cast<char *>(std::malloc(text.size() + 1));
        std::memcpy(owned, text.c_str(), text.size() + 1);
        return WGPUStringView{owned, text.size()};
    };
    char vendor[16];
    std::snprintf(vendor, sizeof(vendor), "0x%04x", adapter->properties.vendorID);
    info->vendor = copy(vendor);
    info->architecture = copy("");
    info->device = copy(adapter->properties.deviceName);
    info->description = copy("PS5MKWii WebGPU on Vulkan");
    info->backendType = WGPUBackendType_Vulkan;
    switch (adapter->properties.deviceType)
    {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
        info->adapterType = WGPUAdapterType_DiscreteGPU;
        break;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
        info->adapterType = WGPUAdapterType_IntegratedGPU;
        break;
    case VK_PHYSICAL_DEVICE_TYPE_CPU:
        info->adapterType = WGPUAdapterType_CPU;
        break;
    default:
        info->adapterType = WGPUAdapterType_Unknown;
        break;
    }
    info->vendorID = adapter->properties.vendorID;
    info->deviceID = adapter->properties.deviceID;
    return WGPUStatus_Success;
}

extern "C" void wgpuAdapterInfoFreeMembers(WGPUAdapterInfo adapterInfo)
{
    std::free(const_cast<char *>(adapterInfo.vendor.data));
    std::free(const_cast<char *>(adapterInfo.architecture.data));
    std::free(const_cast<char *>(adapterInfo.device.data));
    std::free(const_cast<char *>(adapterInfo.description.data));
}

extern "C" WGPUStatus wgpuAdapterGetLimits(WGPUAdapter adapter, WGPULimits *limits)
{
    if (limits == nullptr)
        return WGPUStatus_Error;
    WGPUChainedStruct *next = limits->nextInChain;
    *limits = adapter->limits;
    limits->nextInChain = next; // chained structs (compatibility-mode limits) are left as the caller filled them
    return WGPUStatus_Success;
}

extern "C" void wgpuAdapterGetFeatures(WGPUAdapter adapter, WGPUSupportedFeatures *features)
{
    auto *copy = static_cast<WGPUFeatureName *>(std::malloc(sizeof(WGPUFeatureName) * adapter->supported.size()));
    std::copy(adapter->supported.begin(), adapter->supported.end(), copy);
    features->featureCount = adapter->supported.size();
    features->features = copy;
}

extern "C" void wgpuSupportedFeaturesFreeMembers(WGPUSupportedFeatures supportedFeatures)
{
    std::free(const_cast<WGPUFeatureName *>(supportedFeatures.features));
}

extern "C" WGPUBool wgpuAdapterHasFeature(WGPUAdapter adapter, WGPUFeatureName feature)
{
    return std::find(adapter->supported.begin(), adapter->supported.end(), feature) != adapter->supported.end();
}

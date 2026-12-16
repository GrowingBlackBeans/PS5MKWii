/*
 * PS5MKWii WebGPU layer (option A): the WebGPU C API aurora calls, implemented on Vulkan (RADV on the PS5).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Compiled against Dawn's own generated webgpu.h, from the Dawn commit aurora's pinned Dawn release was built from, so
 * every struct, enum and signature is Dawn's. ps5/webgpu/map.tsv lists every call aurora makes and how it maps; this
 * layer grows through it a part at a time, each checked on the build machine under Vulkan's validation layer
 * (scripts/webgpu_layer_check.sh).
 *
 * The core, shared by every part:
 *   - every handle is a reference-counted Object; wgpu*AddRef / wgpu*Release are common;
 *   - one lock per device (aurora's game, GX worker and render worker threads all call into it, which is why aurora asks
 *     Dawn for ImplicitDeviceSynchronization), held by every call that touches device state;
 *   - one timeline semaphore per device: each submit raises its value; a Vulkan object released while the GPU may still
 *     use it waits in the graveyard until the semaphore passes the last submit that used it;
 *   - futures: every async call (RequestAdapter/Device, MapAsync, OnSubmittedWorkDone) is an Event, due at a semaphore
 *     value (or at once), fired by WaitAny, ProcessEvents, Tick or a submit as its callback mode allows.
 */
#pragma once

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include <webgpu/webgpu.h>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace ps5wgpu
{
// ---- Vulkan entry points, loaded through vkGetInstanceProcAddr (the loader on the build machine, RADV's
// vk_icdGetInstanceProcAddr on the PS5, which has no loader) ----
#define PS5WGPU_VK_GLOBAL(X)                                                                                          \
    X(vkCreateInstance)                                                                                              \
    X(vkEnumerateInstanceExtensionProperties)                                                                        \
    X(vkEnumerateInstanceVersion)
#define PS5WGPU_VK_INSTANCE(X)                                                                                        \
    X(vkDestroyInstance)                                                                                             \
    X(vkEnumeratePhysicalDevices)                                                                                    \
    X(vkGetPhysicalDeviceProperties)                                                                                 \
    X(vkGetPhysicalDeviceFeatures2)                                                                                  \
    X(vkGetPhysicalDeviceQueueFamilyProperties)                                                                      \
    X(vkGetPhysicalDeviceMemoryProperties)                                                                           \
    X(vkEnumerateDeviceExtensionProperties)                                                                          \
    X(vkCreateDevice)                                                                                                \
    X(vkGetDeviceProcAddr)
#define PS5WGPU_VK_DEVICE(X)                                                                                          \
    X(vkDestroyDevice)                                                                                               \
    X(vkGetDeviceQueue)                                                                                              \
    X(vkDeviceWaitIdle)                                                                                              \
    X(vkQueueSubmit)                                                                                                 \
    X(vkCreateSemaphore)                                                                                             \
    X(vkDestroySemaphore)                                                                                            \
    X(vkGetSemaphoreCounterValue)                                                                                    \
    X(vkWaitSemaphores)                                                                                              \
    X(vkCreateBuffer)                                                                                                \
    X(vkDestroyBuffer)                                                                                               \
    X(vkGetBufferMemoryRequirements)                                                                                 \
    X(vkAllocateMemory)                                                                                              \
    X(vkFreeMemory)                                                                                                  \
    X(vkBindBufferMemory)                                                                                            \
    X(vkMapMemory)                                                                                                   \
    X(vkInvalidateMappedMemoryRanges)                                                                                \
    X(vkFlushMappedMemoryRanges)                                                                                     \
    X(vkCreateCommandPool)                                                                                           \
    X(vkDestroyCommandPool)                                                                                          \
    X(vkAllocateCommandBuffers)                                                                                      \
    X(vkFreeCommandBuffers)                                                                                          \
    X(vkBeginCommandBuffer)                                                                                          \
    X(vkEndCommandBuffer)                                                                                            \
    X(vkCmdCopyBuffer)                                                                                               \
    X(vkCmdFillBuffer)                                                                                               \
    X(vkCmdPipelineBarrier)

struct Vk
{
#define PS5WGPU_VK_MEMBER(name) PFN_##name name = nullptr;
    PS5WGPU_VK_GLOBAL(PS5WGPU_VK_MEMBER)
    PS5WGPU_VK_INSTANCE(PS5WGPU_VK_MEMBER)
    PS5WGPU_VK_DEVICE(PS5WGPU_VK_MEMBER)
#undef PS5WGPU_VK_MEMBER
};

PFN_vkGetInstanceProcAddr vk_entry();       // the platform's vkGetInstanceProcAddr
bool load_global(Vk &vk);                   // before any instance
void load_instance(Vk &vk, VkInstance instance);
void load_device(Vk &vk, VkDevice device);

// ---- strings ----
std::string to_string(WGPUStringView view);
WGPUStringView view_of(const std::string &text); // valid while the string lives
WGPUStringView view_of(const char *text);

// ---- objects ----
struct Object
{
    std::atomic<uint32_t> refs{1};
    virtual ~Object() = default;
};

template <typename T> T *add_ref(T *object)
{
    if (object != nullptr)
        object->refs.fetch_add(1, std::memory_order_relaxed);
    return object;
}

template <typename T> void release(T *object)
{
    if (object != nullptr && object->refs.fetch_sub(1, std::memory_order_acq_rel) == 1)
        delete object;
}

// A reference held by another object (a queue's device, a buffer's device).
template <typename T> struct Ref
{
    T *p = nullptr;
    Ref() = default;
    explicit Ref(T *object) : p(add_ref(object)) {}
    Ref(const Ref &other) : p(add_ref(other.p)) {}
    Ref &operator=(const Ref &other)
    {
        if (this != &other)
        {
            release(p);
            p = add_ref(other.p);
        }
        return *this;
    }
    ~Ref() { release(p); }
    T *operator->() const { return p; }
    T *get() const { return p; }
    explicit operator bool() const { return p != nullptr; }
};
} // namespace ps5wgpu

// ---- events: what a future stands for ----
namespace ps5wgpu
{
struct Event
{
    WGPUCallbackMode mode = WGPUCallbackMode_AllowSpontaneous;
    struct WGPUDeviceImpl *device = nullptr; // null: due at once (adapter and device requests)
    uint64_t serial = 0;                     // due once the device's semaphore reaches it
    std::function<void(bool cancelled)> fire;
    bool done = false;
};
} // namespace ps5wgpu

struct WGPUInstanceImpl : ps5wgpu::Object
{
    ps5wgpu::Vk vk;
    VkInstance instance = VK_NULL_HANDLE;
    std::recursive_mutex events_lock;
    std::map<uint64_t, ps5wgpu::Event> events;
    uint64_t next_future = 1;
    std::vector<struct WGPUDeviceImpl *> devices; // not owned: each device registers and unregisters itself
    ~WGPUInstanceImpl() override;

    uint64_t add_event(ps5wgpu::Event event); // returns the future id
    // Fire the due events this caller may fire: in WaitAny every mode, elsewhere AllowProcessEvents and
    // AllowSpontaneous. Returns how many fired.
    unsigned fire_due(bool in_wait_any, const std::vector<uint64_t> *only = nullptr);
};

// The display surface (VK_KHR_display on the PS5). Its configure, acquire and present come with the presentation part;
// the object and its reference counting are the core's.
struct WGPUSurfaceImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUInstanceImpl> instance;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
};

struct WGPUAdapterImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUInstanceImpl> instance;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceFeatures features{};
    bool timeline_semaphores = false;
    uint32_t queue_family = UINT32_MAX;
    std::vector<WGPUFeatureName> supported;
    WGPULimits limits{};
};

struct WGPUQueueImpl;

struct WGPUDeviceImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUAdapterImpl> adapter;
    ps5wgpu::Vk vk;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue vk_queue = VK_NULL_HANDLE;
    uint32_t queue_family = 0;
    VkPhysicalDeviceMemoryProperties memory{};
    WGPULimits limits{};
    std::vector<WGPUFeatureName> features;
    std::recursive_mutex lock; // the device lock

    // The timeline: `submitted` is the value of the last submit; the GPU has finished everything up to `completed()`.
    VkSemaphore timeline = VK_NULL_HANDLE;
    uint64_t submitted = 0;
    std::atomic<uint64_t> completed_cache{0};
    uint64_t completed();
    bool wait(uint64_t serial, uint64_t timeout_ns); // true when reached

    // Command buffers this device records by itself (QueueWriteBuffer, mappedAtCreation uploads): submitted ahead of
    // the next submit, so they run in queue order.
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer pending = VK_NULL_HANDLE;
    VkCommandBuffer begin_pending();
    void flush_pending(std::vector<VkCommandBuffer> &into);

    // Vulkan objects released while the GPU may still use them, each with the serial it waits for.
    std::vector<std::pair<uint64_t, std::function<void()>>> graveyard;
    void bury(uint64_t serial, std::function<void()> destroy);
    void collect(); // destroys what the GPU is done with

    WGPUQueueImpl *queue = nullptr; // not owned: see WGPUQueueImpl
    WGPULoggingCallbackInfo logging{};
    WGPUUncapturedErrorCallbackInfo uncaptured{};
    WGPUDeviceLostCallbackInfo lost{};
    void log(WGPULoggingType type, const std::string &message);
    void error(WGPUErrorType type, const std::string &message);

    // Memory: a type with all of `wanted` (and, preferably, all of `preferred`) among `allowed` bits.
    uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred) const;

    // A submit of these command buffers (after any pending ones), signalling the next timeline value.
    uint64_t submit(std::vector<VkCommandBuffer> buffers);

    ~WGPUDeviceImpl() override;
};

struct WGPUQueueImpl : ps5wgpu::Object
{
    // The queue keeps its device alive; the device only points back (cleared when the queue goes), so there is no cycle.
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    ~WGPUQueueImpl() override;
};

struct WGPUBufferImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint64_t size = 0;
    WGPUBufferUsage usage = 0;
    bool host_visible = false;
    bool host_coherent = false;
    uint8_t *mapped = nullptr; // persistent mapping of host-visible memory
    uint64_t last_use = 0;     // the last submit that used it

    WGPUBufferMapState state = WGPUBufferMapState_Unmapped;
    uint64_t map_offset = 0, map_size = 0;
    WGPUMapMode map_mode = 0;
    uint64_t map_generation = 0; // raised by every MapAsync and Unmap: a stale map callback reports Aborted
    // mappedAtCreation of memory the CPU cannot see: written here, copied on Unmap.
    VkBuffer staging = VK_NULL_HANDLE;
    VkDeviceMemory staging_memory = VK_NULL_HANDLE;
    uint8_t *staging_mapped = nullptr;
    bool destroyed = false;

    void destroy_now_or_later();
    ~WGPUBufferImpl() override;
};

struct WGPUCommandEncoderImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<ps5wgpu::Ref<WGPUBufferImpl>> buffers; // used: their last_use becomes the submit's serial
    bool finished = false;
    ~WGPUCommandEncoderImpl() override;
};

struct WGPUCommandBufferImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<ps5wgpu::Ref<WGPUBufferImpl>> buffers;
    bool submitted = false;
    ~WGPUCommandBufferImpl() override;
};

namespace ps5wgpu
{
// The conservative order WebGPU promises, for this first version: everything before the barrier, in every stage, is done
// and visible before anything after it. Correct, if slower than per-resource barriers; synchronization validation checks it.
void full_barrier(const Vk &vk, VkCommandBuffer cmd);
// At the end of a command buffer: what it wrote is visible to the CPU (mapped reads).
void host_barrier(const Vk &vk, VkCommandBuffer cmd);

// A Vulkan buffer with its own memory: of a type with all of `wanted`, preferably also `preferred`. Host-visible memory
// is mapped for good (`mapped`, `coherent` set). False if no memory type fits or Vulkan refuses.
struct VkBufferMemory
{
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    bool host_visible = false;
    bool coherent = false;
};
bool make_buffer(WGPUDeviceImpl *device, uint64_t size, VkBufferUsageFlags usage, VkMemoryPropertyFlags wanted,
                 VkMemoryPropertyFlags preferred, VkBufferMemory &out);
void free_buffer(WGPUDeviceImpl *device, VkBufferMemory &buffer);
} // namespace ps5wgpu

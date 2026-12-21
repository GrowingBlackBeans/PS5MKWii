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
#include <chrono>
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
    X(vkDestroySurfaceKHR) \
    X(vkGetPhysicalDeviceSurfaceSupportKHR) \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR) \
    X(vkGetPhysicalDeviceDisplayPropertiesKHR) \
    X(vkGetDisplayModePropertiesKHR) \
    X(vkCreateDisplayPlaneSurfaceKHR) \
    X(vkCreateHeadlessSurfaceEXT) \
    X(vkGetPhysicalDeviceFormatProperties)                                                                           \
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
    X(vkCreateImage)                                                                                                 \
    X(vkDestroyImage)                                                                                                \
    X(vkGetImageMemoryRequirements)                                                                                  \
    X(vkBindImageMemory)                                                                                             \
    X(vkCreateImageView)                                                                                             \
    X(vkDestroyImageView)                                                                                            \
    X(vkCreateSampler)                                                                                               \
    X(vkCreateShaderModule)                                                                                          \
    X(vkDestroyShaderModule)                                                                                         \
    X(vkDestroySampler)                                                                                              \
    X(vkCmdCopyBufferToImage)                                                                                        \
    X(vkCmdCopyImageToBuffer)                                                                                        \
    X(vkCmdCopyImage)                                                                                                \
    X(vkCmdClearColorImage)                                                                                          \
    X(vkCmdClearDepthStencilImage)                                                                                   \
    X(vkCreateDescriptorSetLayout)                                                                                \
    X(vkDestroyDescriptorSetLayout)                                                                               \
    X(vkCreatePipelineLayout)                                                                                     \
    X(vkDestroyPipelineLayout)                                                                                    \
    X(vkCreateDescriptorPool)                                                                                     \
    X(vkDestroyDescriptorPool)                                                                                    \
    X(vkAllocateDescriptorSets)                                                                                   \
    X(vkFreeDescriptorSets)                                                                                       \
    X(vkUpdateDescriptorSets)                                                                                     \
    X(vkCreateGraphicsPipelines)                                                                                  \
    X(vkCreateComputePipelines)                                                                                   \
    X(vkDestroyPipeline)                                                                                          \
    X(vkCmdBindPipeline)                                                                                          \
    X(vkCmdBindDescriptorSets)                                                                                    \
    X(vkCmdPushConstants)                                                                                         \
    X(vkCmdDispatch)                                                                                              \
    X(vkCmdBeginRendering) \
    X(vkCmdEndRendering) \
    X(vkCmdSetViewport) \
    X(vkCmdSetScissor) \
    X(vkCmdSetBlendConstants) \
    X(vkCmdSetStencilReference) \
    X(vkCmdBindVertexBuffers) \
    X(vkCmdBindIndexBuffer) \
    X(vkCmdDraw) \
    X(vkCmdDrawIndexed) \
    X(vkCreateSwapchainKHR) \
    X(vkDestroySwapchainKHR) \
    X(vkGetSwapchainImagesKHR) \
    X(vkAcquireNextImageKHR) \
    X(vkQueuePresentKHR) \
    X(vkCmdBlitImage) \
    X(vkQueueWaitIdle) \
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

// An object whose Vulkan handles commands use (pipelines, bind groups): freed only once the last submit that used it is
// done. `mark_used` runs at each submit; a bind group passes it on to the buffers and textures it holds.
struct Tracked : Object
{
    uint64_t last_use = 0;
    virtual void mark_used(uint64_t serial) { last_use = serial; }
};

template <typename T> T *add_ref(T *object)
{
    if (object != nullptr)
        object->refs.fetch_add(1, std::memory_order_relaxed);
    return object;
}

// Set once the program is ending (device.cpp): from then on nothing is freed and Vulkan is not called. aurora keeps a few
// objects in statics, whose destructors run inside exit(), when the driver's own statics may already be gone.
extern std::atomic<bool> exiting;

template <typename T> void release(T *object)
{
    if (object != nullptr && object->refs.fetch_sub(1, std::memory_order_acq_rel) == 1 &&
        !exiting.load(std::memory_order_acquire))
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

namespace ps5wgpu
{
using Clock = std::chrono::steady_clock;
void count_shader(bool loaded, Clock::time_point started); // ps5wgpu_compile_stats (shader.cpp)
void count_pipeline(Clock::time_point started);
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

struct WGPUSurfaceImpl; // presentation: defined after textures

struct WGPUAdapterImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUInstanceImpl> instance;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceFeatures features{};
    bool timeline_semaphores = false;
    bool dynamic_rendering = false; // Vulkan 1.3: render passes without VkRenderPass objects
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
    std::map<std::string, VkSampler> samplers; // identical samplers share one VkSampler, freed with the device
    // Bind groups come from shared descriptor pools; another pool is made when the last one is full.
    std::vector<VkDescriptorPool> descriptor_pools;
    bool allocate_set(VkDescriptorSetLayout layout, VkDescriptorSet &set, VkDescriptorPool &from);
    WGPULoggingCallbackInfo logging{};
    WGPUUncapturedErrorCallbackInfo uncaptured{};
    WGPUDeviceLostCallbackInfo lost{};
    // The application's store for compiled shaders (Dawn's device cache; aurora keeps it in dawn_cache.db). May be absent.
    WGPUDawnLoadCacheDataCallbackInfo cache_load{};
    WGPUDawnStoreCacheDataCallbackInfo cache_store{};
    void log(WGPULoggingType type, const std::string &message);
    void error(WGPUErrorType type, const std::string &message);

    // Memory: a type with all of `wanted` (and, preferably, all of `preferred`) among `allowed` bits.
    uint32_t memory_type(uint32_t allowed, VkMemoryPropertyFlags wanted, VkMemoryPropertyFlags preferred) const;

    // A submit of these command buffers (after any pending ones), signalling the next timeline value.
    // `wait` (a binary semaphore, waited for at transfer) and `signal` (another, signalled with the timeline): for
    // presentation, which hands images to and from the display.
    uint64_t submit(std::vector<VkCommandBuffer> buffers, VkSemaphore wait = VK_NULL_HANDLE,
                    VkSemaphore signal = VK_NULL_HANDLE);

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
    std::vector<ps5wgpu::Ref<struct WGPUTextureImpl>> textures;
    std::vector<ps5wgpu::Ref<ps5wgpu::Tracked>> tracked; // pipelines and bind groups the commands use
    bool finished = false;
    bool in_pass = false; // a pass is open: the encoder takes no other command until it ends
    ~WGPUCommandEncoderImpl() override;
};

struct WGPUCommandBufferImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    std::vector<ps5wgpu::Ref<WGPUBufferImpl>> buffers;
    std::vector<ps5wgpu::Ref<struct WGPUTextureImpl>> textures;
    std::vector<ps5wgpu::Ref<ps5wgpu::Tracked>> tracked;
    bool submitted = false;
    ~WGPUCommandBufferImpl() override;
};

// ---- textures ----
namespace ps5wgpu
{
struct FormatInfo
{
    WGPUTextureFormat format;
    VkFormat vk;
    uint32_t block_bytes; // bytes per texel, or per 4x4 block for BC formats
    uint32_t block_w, block_h;
    VkImageAspectFlags aspects;
};
const FormatInfo *format_info(WGPUTextureFormat format);           // null: not a format aurora uses
VkFormat vk_format(WGPUDeviceImpl *device, WGPUTextureFormat format); // what the device will make it as
} // namespace ps5wgpu

// Every texture lives in VK_IMAGE_LAYOUT_GENERAL from its creation on: valid for every use, so no layout has to be tracked
// across command buffers recorded in one order and submitted in another. Correct first; per-use layouts (and the
// compression AMD keeps in them) are a later optimisation.
struct WGPUTextureImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkFormat vk_format = VK_FORMAT_UNDEFINED;
    const ps5wgpu::FormatInfo *info = nullptr;
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    WGPUTextureDimension dimension = WGPUTextureDimension_2D;
    WGPUExtent3D size{};
    uint32_t mips = 1, samples = 1;
    WGPUTextureUsage usage = 0;
    uint64_t last_use = 0;
    bool destroyed = false;
    void destroy_now_or_later();
    ~WGPUTextureImpl() override;
};

struct WGPUTextureViewImpl : ps5wgpu::Tracked
{
    ps5wgpu::Ref<WGPUTextureImpl> texture;
    VkImageView view = VK_NULL_HANDLE;
    // For drawing into: a view of every aspect of the format, when `view` has fewer (a stencil-only view of a combined
    // depth-stencil format, which Vulkan attachments do not take). Otherwise the same as `view`.
    VkImageView attachment = VK_NULL_HANDLE;
    void mark_used(uint64_t serial) override
    {
        last_use = serial;
        texture->last_use = serial;
    }
    WGPUTextureFormat format = WGPUTextureFormat_Undefined;
    VkImageAspectFlags aspects = 0;
    uint32_t base_mip = 0, mips = 1, base_layer = 0, layers = 1;
    ~WGPUTextureViewImpl() override;
};

struct WGPUSamplerImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkSampler sampler = VK_NULL_HANDLE; // owned by the device's cache
};

// A WGSL module, compiled by Tint when it is made: one Vulkan shader module per entry point, as Vulkan pipelines take
// them. A module whose WGSL fails to compile is still made, as in Dawn, but marked invalid: the error is reported once,
// and any pipeline made from it fails.
struct WGPUShaderModuleImpl : ps5wgpu::Object
{
    struct Entry
    {
        std::string name;
        VkShaderStageFlagBits stage = VK_SHADER_STAGE_VERTEX_BIT;
        VkShaderModule module = VK_NULL_HANDLE;
    };
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    bool valid = false;
    std::vector<Entry> entries;
    // The entry point a pipeline names (null name: the module's only one of `stage`), or null.
    const Entry *find(const char *name, size_t length, VkShaderStageFlagBits stage) const;
    ~WGPUShaderModuleImpl() override;
};

// ---- bind groups and pipelines ----
struct WGPUBindGroupLayoutImpl : ps5wgpu::Object
{
    struct Binding
    {
        uint32_t binding = 0;
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        bool dynamic = false;
    };
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    std::vector<Binding> bindings; // by binding number, the order dynamic offsets come in
    uint32_t dynamic_count = 0;
    const Binding *find(uint32_t binding) const;
    ~WGPUBindGroupLayoutImpl() override;
};

struct WGPUBindGroupImpl : ps5wgpu::Tracked
{
    ps5wgpu::Ref<WGPUBindGroupLayoutImpl> layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    std::vector<ps5wgpu::Ref<WGPUBufferImpl>> buffers; // kept alive, and marked used with the group
    std::vector<ps5wgpu::Ref<WGPUTextureViewImpl>> views;
    std::vector<ps5wgpu::Ref<WGPUSamplerImpl>> samplers;
    void mark_used(uint64_t serial) override;
    ~WGPUBindGroupImpl() override;
};

struct WGPUPipelineLayoutImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    std::vector<ps5wgpu::Ref<WGPUBindGroupLayoutImpl>> groups;
    uint32_t immediate_size = 0; // bytes of immediates: a push-constant range at offset 0, for every stage
    ~WGPUPipelineLayoutImpl() override;
};

// Both kinds of pipeline: a Vulkan pipeline and the layout it was made with.
struct PipelineBase : ps5wgpu::Tracked
{
    ps5wgpu::Ref<WGPUPipelineLayoutImpl> layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    ~PipelineBase() override;
};
struct WGPURenderPipelineImpl : PipelineBase
{
};
struct WGPUComputePipelineImpl : PipelineBase
{
};

// The bind groups a pass has set, bound for the pipeline in use when work is recorded (WebGPU allows them in any order).
struct PassBindings
{
    struct Slot
    {
        ps5wgpu::Ref<WGPUBindGroupImpl> group;
        std::vector<uint32_t> offsets;
        bool dirty = false;
    };
    std::vector<Slot> slots;
    std::vector<uint8_t> immediates; // SetImmediates data, pushed before each draw or dispatch
    bool immediates_dirty = false;
    // Binds what changed (everything, after a pipeline change); false with an error if the pipeline lacks a group.
    bool flush(WGPUDeviceImpl *device, VkCommandBuffer cmd, VkPipelineBindPoint point, PipelineBase *pipeline,
               bool pipeline_changed);
};

struct WGPUComputePassEncoderImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUCommandEncoderImpl> encoder;
    ps5wgpu::Ref<WGPUComputePipelineImpl> pipeline;
    bool pipeline_changed = false;
    PassBindings bindings;
    bool ended = false;
    ~WGPUComputePassEncoderImpl() override = default;
};

struct WGPURenderPassEncoderImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUCommandEncoderImpl> encoder;
    ps5wgpu::Ref<WGPURenderPipelineImpl> pipeline;
    bool pipeline_changed = false;
    PassBindings bindings;
    bool has_index_buffer = false;
    uint32_t width = 0, height = 0; // of the attachments: the default viewport and scissor
    bool ended = false;
    ~WGPURenderPassEncoderImpl() override = default;
};

// A surface: the console's display (VK_KHR_display) or, on the build machine, none (headless). The frame aurora draws
// is an ordinary texture of the configured size; Present copies it into the next swapchain image (scaling if the
// display's size differs), so swapchain images never meet the rest of the layer and its one-layout rule.
struct WGPUSurfaceImpl : ps5wgpu::Object
{
    ps5wgpu::Ref<WGPUInstanceImpl> instance;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    VkExtent2D display_extent{}; // a display surface's fixed size; zero when the swapchain takes any size

    // While configured:
    ps5wgpu::Ref<WGPUDeviceImpl> device;
    WGPUSurfaceConfiguration config{};
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    VkExtent2D extent{};
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::vector<VkImage> images;
    std::vector<VkSemaphore> rendered;           // per image: the copy is done, the display may show it
    std::vector<VkSemaphore> acquired;           // a ring: the image is ready to be written
    std::vector<uint64_t> acquired_free_at;      // the submit after which each acquire semaphore may be used again
    size_t next_acquire = 0;
    ps5wgpu::Ref<WGPUTextureImpl> frame;          // what GetCurrentTexture hands out
    WGPUSurfaceGetCurrentTextureStatus last = WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal;
    void unconfigure();
    ~WGPUSurfaceImpl() override;
};

// aurora never makes one (no timestamp or occlusion features are offered); its wrappers only release null ones.
struct WGPUQuerySetImpl : ps5wgpu::Object
{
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

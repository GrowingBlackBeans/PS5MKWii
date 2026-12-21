/*
 * PS5MKWii WebGPU layer: surfaces and presentation.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The console's display comes through VK_KHR_display, as Spike 2 showed frames (3840x2160 at 59.94 Hz on firmware
 * 13.60); the build machine tests the same code on a headless surface. aurora draws each frame into an ordinary texture
 * of the size it configured; Present waits for the next swapchain image, copies the frame in (scaling it if the
 * display's size differs, as a 1920x1080 frame on the 4K display) and hands it to the display. With Fifo, as on the
 * console, Present waits for the display's refresh: that is aurora's frame pacing.
 */
#include "internal.hpp"

#include "ps5_webgpu.h"

#include <algorithm>
#include <cstdlib>

#if defined(__PROSPERO__)
extern "C" int sceSystemServiceHideSplashScreen(void);
#endif

using namespace ps5wgpu;

namespace
{
struct SurfaceFormat
{
    VkFormat vk;
    WGPUTextureFormat wgpu;
};
const SurfaceFormat kSurfaceFormats[] = {
    {VK_FORMAT_B8G8R8A8_UNORM, WGPUTextureFormat_BGRA8Unorm},
    {VK_FORMAT_R8G8B8A8_UNORM, WGPUTextureFormat_RGBA8Unorm},
    {VK_FORMAT_B8G8R8A8_SRGB, WGPUTextureFormat_BGRA8UnormSrgb},
    {VK_FORMAT_R8G8B8A8_SRGB, WGPUTextureFormat_RGBA8UnormSrgb},
    {VK_FORMAT_A2B10G10R10_UNORM_PACK32, WGPUTextureFormat_RGB10A2Unorm},
};

WGPUTextureFormat wgpu_surface_format(VkFormat f)
{
    for (const auto &s : kSurfaceFormats)
        if (s.vk == f)
            return s.wgpu;
    return WGPUTextureFormat_Undefined;
}

WGPUPresentMode wgpu_present_mode(VkPresentModeKHR m)
{
    switch (m)
    {
    case VK_PRESENT_MODE_FIFO_KHR:
        return WGPUPresentMode_Fifo;
    case VK_PRESENT_MODE_FIFO_RELAXED_KHR:
        return WGPUPresentMode_FifoRelaxed;
    case VK_PRESENT_MODE_IMMEDIATE_KHR:
        return WGPUPresentMode_Immediate;
    case VK_PRESENT_MODE_MAILBOX_KHR:
        return WGPUPresentMode_Mailbox;
    default:
        return WGPUPresentMode_Undefined;
    }
}

template <typename T> T *copy_out(const std::vector<T> &v)
{
    auto *p = static_cast<T *>(std::malloc(sizeof(T) * std::max<size_t>(1, v.size())));
    std::copy(v.begin(), v.end(), p);
    return p;
}
std::vector<VkPhysicalDevice> physical_devices(WGPUInstance instance)
{
    uint32_t count = 0;
    instance->vk.vkEnumeratePhysicalDevices(instance->instance, &count, nullptr);
    std::vector<VkPhysicalDevice> gpus(count);
    instance->vk.vkEnumeratePhysicalDevices(instance->instance, &count, gpus.data());
    return gpus;
}

// The display's largest mode, the fastest of those (Spike 2 found one: 4K at 59.94 Hz). False if this GPU has no display.
bool best_display_mode(const Vk &vk, VkPhysicalDevice gpu, VkDisplayModePropertiesKHR &best)
{
    if (vk.vkGetPhysicalDeviceDisplayPropertiesKHR == nullptr || vk.vkGetDisplayModePropertiesKHR == nullptr)
        return false;
    uint32_t displays = 1;
    VkDisplayPropertiesKHR display{};
    if (vk.vkGetPhysicalDeviceDisplayPropertiesKHR(gpu, &displays, &display) < VK_SUCCESS || displays == 0)
        return false;
    uint32_t modes = 0;
    vk.vkGetDisplayModePropertiesKHR(gpu, display.display, &modes, nullptr);
    std::vector<VkDisplayModePropertiesKHR> list(modes);
    vk.vkGetDisplayModePropertiesKHR(gpu, display.display, &modes, list.data());
    if (modes == 0)
        return false;
    const auto area = [](const VkDisplayModePropertiesKHR &m) {
        return uint64_t{m.parameters.visibleRegion.width} * m.parameters.visibleRegion.height;
    };
    best = *std::max_element(list.begin(), list.end(), [&](const auto &a, const auto &b) {
        return area(a) != area(b) ? area(a) < area(b) : a.parameters.refreshRate < b.parameters.refreshRate;
    });
    return true;
}

// The system's splash screen covers the app until the app hides it (Spike 2, 16 Dec 2026), so it is hidden once, when the
// first frame has been handed to the display.
void hide_splash_screen()
{
#if defined(__PROSPERO__)
    static bool hidden = false; // presents are serialised by the device's lock
    if (!hidden)
        hidden = sceSystemServiceHideSplashScreen() == 0;
#endif
}
} // namespace

extern "C" bool ps5wgpu_display_mode(uint32_t *width, uint32_t *height, uint32_t *refresh_millihertz)
{
    const WGPUInstance instance = wgpuCreateInstance(nullptr);
    if (instance == nullptr)
        return false;
    bool found = false;
    for (VkPhysicalDevice gpu : physical_devices(instance))
    {
        VkDisplayModePropertiesKHR best{};
        if (!best_display_mode(instance->vk, gpu, best))
            continue;
        *width = best.parameters.visibleRegion.width;
        *height = best.parameters.visibleRegion.height;
        *refresh_millihertz = best.parameters.refreshRate;
        found = true;
        break;
    }
    wgpuInstanceRelease(instance);
    return found;
}

// ---- the surface ----
extern "C" WGPUSurface wgpuInstanceCreateSurface(WGPUInstance instance, WGPUSurfaceDescriptor const *descriptor)
{
    const Vk &vk = instance->vk;
    WGPUSType source = WGPUSType(0);
    for (const WGPUChainedStruct *c = descriptor->nextInChain; c != nullptr; c = c->next)
        if (c->sType == PS5WGPU_STYPE_SURFACE_SOURCE_DISPLAY || c->sType == PS5WGPU_STYPE_SURFACE_SOURCE_HEADLESS)
            source = c->sType;
    auto *s = new WGPUSurfaceImpl;
    s->instance = Ref<WGPUInstanceImpl>(instance);
    if (source == PS5WGPU_STYPE_SURFACE_SOURCE_HEADLESS && vk.vkCreateHeadlessSurfaceEXT != nullptr)
    {
        VkHeadlessSurfaceCreateInfoEXT ci{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
        if (vk.vkCreateHeadlessSurfaceEXT(instance->instance, &ci, nullptr, &s->surface) == VK_SUCCESS)
            return s;
    }
    else if (source == PS5WGPU_STYPE_SURFACE_SOURCE_DISPLAY && vk.vkCreateDisplayPlaneSurfaceKHR != nullptr)
    {
        for (VkPhysicalDevice gpu : physical_devices(instance)) // the first GPU with a display
        {
            VkDisplayModePropertiesKHR best{};
            if (!best_display_mode(vk, gpu, best))
                continue;
            VkDisplaySurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
            ci.displayMode = best.displayMode;
            ci.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
            ci.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
            ci.imageExtent = best.parameters.visibleRegion;
            if (vk.vkCreateDisplayPlaneSurfaceKHR(instance->instance, &ci, nullptr, &s->surface) == VK_SUCCESS)
            {
                s->display_extent = ci.imageExtent;
                return s;
            }
        }
    }
    // WebGPU makes no error callback for an instance: the null surface is the answer (aurora logs it).
    release(s);
    return nullptr;
}

WGPUSurfaceImpl::~WGPUSurfaceImpl()
{
    unconfigure();
    if (surface != VK_NULL_HANDLE)
        instance->vk.vkDestroySurfaceKHR(instance->instance, surface, nullptr);
}

extern "C" void wgpuSurfaceAddRef(WGPUSurface surface)
{
    add_ref(surface);
}
extern "C" void wgpuSurfaceRelease(WGPUSurface surface)
{
    release(surface);
}

// ---- capabilities ----
extern "C" WGPUStatus wgpuSurfaceGetCapabilities(WGPUSurface surface, WGPUAdapter adapter, WGPUSurfaceCapabilities *capabilities)
{
    const Vk &vk = surface->instance->vk;
    VkBool32 supported = VK_FALSE;
    vk.vkGetPhysicalDeviceSurfaceSupportKHR(adapter->physical, adapter->queue_family, surface->surface, &supported);
    if (!supported)
        return WGPUStatus_Error;
    uint32_t count = 0;
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(adapter->physical, surface->surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> vk_formats(count);
    vk.vkGetPhysicalDeviceSurfaceFormatsKHR(adapter->physical, surface->surface, &count, vk_formats.data());
    std::vector<WGPUTextureFormat> formats;
    for (const auto &f : vk_formats)
    {
        const WGPUTextureFormat w = wgpu_surface_format(f.format);
        if (w != WGPUTextureFormat_Undefined && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR &&
            std::find(formats.begin(), formats.end(), w) == formats.end())
            formats.push_back(w);
    }
    vk.vkGetPhysicalDeviceSurfacePresentModesKHR(adapter->physical, surface->surface, &count, nullptr);
    std::vector<VkPresentModeKHR> vk_modes(count);
    vk.vkGetPhysicalDeviceSurfacePresentModesKHR(adapter->physical, surface->surface, &count, vk_modes.data());
    std::vector<WGPUPresentMode> modes;
    for (VkPresentModeKHR m : vk_modes)
        if (wgpu_present_mode(m) != WGPUPresentMode_Undefined)
            modes.push_back(wgpu_present_mode(m));
    capabilities->usages = WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_TextureBinding | WGPUTextureUsage_CopySrc |
                           WGPUTextureUsage_CopyDst;
    capabilities->formatCount = formats.size();
    capabilities->formats = copy_out(formats);
    capabilities->presentModeCount = modes.size();
    capabilities->presentModes = copy_out(modes);
    const std::vector<WGPUCompositeAlphaMode> alpha{WGPUCompositeAlphaMode_Opaque};
    capabilities->alphaModeCount = alpha.size();
    capabilities->alphaModes = copy_out(alpha);
    return WGPUStatus_Success;
}

extern "C" void wgpuSurfaceCapabilitiesFreeMembers(WGPUSurfaceCapabilities capabilities)
{
    std::free(const_cast<WGPUTextureFormat *>(capabilities.formats));
    std::free(const_cast<WGPUPresentMode *>(capabilities.presentModes));
    std::free(const_cast<WGPUCompositeAlphaMode *>(capabilities.alphaModes));
}

// ---- configure ----
void WGPUSurfaceImpl::unconfigure()
{
    if (!device)
        return;
    WGPUDeviceImpl *d = device.get();
    {
        std::lock_guard guard(d->lock);
        d->vk.vkQueueWaitIdle(d->vk_queue); // the display is done with every image and semaphore
        d->collect();
        for (VkSemaphore sem : rendered)
            d->vk.vkDestroySemaphore(d->device, sem, nullptr);
        for (VkSemaphore sem : acquired)
            d->vk.vkDestroySemaphore(d->device, sem, nullptr);
        d->vk.vkDestroySwapchainKHR(d->device, swapchain, nullptr);
        rendered.clear();
        acquired.clear();
        acquired_free_at.clear();
        images.clear();
        swapchain = VK_NULL_HANDLE;
        frame = Ref<WGPUTextureImpl>();
    }
    device = Ref<WGPUDeviceImpl>();
}

extern "C" void wgpuSurfaceUnconfigure(WGPUSurface surface)
{
    surface->unconfigure();
}

extern "C" void wgpuSurfaceConfigure(WGPUSurface surface, WGPUSurfaceConfiguration const *config)
{
    surface->unconfigure();
    WGPUDeviceImpl *device = config->device;
    std::lock_guard guard(device->lock);
    const Vk &ivk = surface->instance->vk;
    const VkPhysicalDevice gpu = device->adapter->physical;
    const auto fail = [&](const char *why) { device->error(WGPUErrorType_Validation, std::string("Surface Configure: ") + why); };
    if (config->width == 0 || config->height == 0 || format_info(config->format) == nullptr)
        return fail("empty size or unsupported format");

    VkSurfaceCapabilitiesKHR caps{};
    ivk.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface->surface, &caps);
    if (!(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        return fail("the display's images cannot be copied into");
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == UINT32_MAX) // the swapchain sets the size: the configured one
        extent = {std::clamp(config->width, caps.minImageExtent.width, caps.maxImageExtent.width),
                  std::clamp(config->height, caps.minImageExtent.height, caps.maxImageExtent.height)};

    // The display's format: the configured one if it has it, otherwise its first (the copy converts).
    uint32_t count = 0;
    ivk.vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface->surface, &count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(count);
    ivk.vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface->surface, &count, formats.data());
    if (formats.empty())
        return fail("the display offers no format");
    VkSurfaceFormatKHR chosen = formats[0];
    const VkFormat wanted = vk_format(device, config->format);
    for (const auto &f : formats)
        if (f.format == wanted && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
            chosen = f;

    VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR; // always there
    ivk.vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface->surface, &count, nullptr);
    std::vector<VkPresentModeKHR> modes(count);
    ivk.vkGetPhysicalDeviceSurfacePresentModesKHR(gpu, surface->surface, &count, modes.data());
    for (VkPresentModeKHR m : modes)
        if (wgpu_present_mode(m) == config->presentMode)
            mode = m;

    VkCompositeAlphaFlagBitsKHR alpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    for (uint32_t bit = 1; bit != 0 && bit <= VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR; bit <<= 1)
        if (caps.supportedCompositeAlpha & bit)
        {
            alpha = static_cast<VkCompositeAlphaFlagBitsKHR>(bit);
            break;
        }

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface->surface;
    ci.minImageCount = std::max(caps.minImageCount + 1, 3u);
    if (caps.maxImageCount != 0)
        ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = chosen.format;
    ci.imageColorSpace = chosen.colorSpace;
    ci.imageExtent = extent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform = (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) ? VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR
                                                                                         : caps.currentTransform;
    ci.compositeAlpha = alpha;
    ci.presentMode = mode;
    ci.clipped = VK_TRUE;
    if (device->vk.vkCreateSwapchainKHR(device->device, &ci, nullptr, &surface->swapchain) != VK_SUCCESS)
    {
        surface->swapchain = VK_NULL_HANDLE;
        return fail("vkCreateSwapchainKHR failed");
    }
    device->vk.vkGetSwapchainImagesKHR(device->device, surface->swapchain, &count, nullptr);
    surface->images.resize(count);
    device->vk.vkGetSwapchainImagesKHR(device->device, surface->swapchain, &count, surface->images.data());
    const VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    surface->rendered.resize(count);
    surface->acquired.resize(count + 1);
    surface->acquired_free_at.assign(count + 1, 0);
    for (VkSemaphore &sem : surface->rendered)
        device->vk.vkCreateSemaphore(device->device, &sci, nullptr, &sem);
    for (VkSemaphore &sem : surface->acquired)
        device->vk.vkCreateSemaphore(device->device, &sci, nullptr, &sem);
    surface->next_acquire = 0;
    surface->extent = extent;
    surface->format = chosen.format;
    surface->config = *config;
    surface->config.nextInChain = nullptr;
    surface->config.viewFormats = nullptr; // not kept: the frame texture below has them
    surface->device = Ref<WGPUDeviceImpl>(device);

    // The frame aurora draws into.
    WGPUTextureDescriptor td{};
    td.usage = config->usage | WGPUTextureUsage_RenderAttachment | WGPUTextureUsage_CopySrc;
    td.dimension = WGPUTextureDimension_2D;
    td.size = {config->width, config->height, 1};
    td.format = config->format;
    td.mipLevelCount = 1;
    td.sampleCount = 1;
    td.viewFormatCount = config->viewFormatCount;
    td.viewFormats = config->viewFormats;
    WGPUTexture t = wgpuDeviceCreateTexture(device, &td);
    surface->frame = Ref<WGPUTextureImpl>(t);
    release(t);
    surface->last = WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal;
}

// ---- each frame ----
extern "C" void wgpuSurfaceGetCurrentTexture(WGPUSurface surface, WGPUSurfaceTexture *surfaceTexture)
{
    surfaceTexture->texture = nullptr;
    if (!surface->device || !surface->frame)
    {
        surfaceTexture->status = WGPUSurfaceGetCurrentTextureStatus_Error;
        return;
    }
    surfaceTexture->status = surface->last;
    if (surface->last == WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal ||
        surface->last == WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal)
        surfaceTexture->texture = add_ref(surface->frame.get());
}

extern "C" WGPUStatus wgpuSurfacePresent(WGPUSurface surface)
{
    if (!surface->device)
        return WGPUStatus_Error;
    WGPUDeviceImpl *device = surface->device.get();
    {
        std::lock_guard guard(device->lock);
        const Vk &vk = device->vk;
        const size_t k = surface->next_acquire;
        // An acquire semaphore is used again only once the submit that waited on it is done.
        if (surface->acquired_free_at[k] > device->completed())
            device->wait(surface->acquired_free_at[k], UINT64_MAX);
        uint32_t index = 0;
        VkResult r = vk.vkAcquireNextImageKHR(device->device, surface->swapchain, UINT64_MAX, surface->acquired[k],
                                              VK_NULL_HANDLE, &index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR || r < VK_SUCCESS)
        {
            surface->last = r == VK_ERROR_SURFACE_LOST_KHR ? WGPUSurfaceGetCurrentTextureStatus_Lost
                                                           : WGPUSurfaceGetCurrentTextureStatus_Outdated;
            return WGPUStatus_Error;
        }
        surface->last = r == VK_SUBOPTIMAL_KHR ? WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal
                                               : WGPUSurfaceGetCurrentTextureStatus_SuccessOptimal;

        WGPUTextureImpl *frame = surface->frame.get();
        const VkImage image = surface->images[index];
        VkCommandBuffer cmd = device->begin_pending();
        full_barrier(vk, cmd); // everything drawn into the frame is done
        VkImageMemoryBarrier to_dst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        to_dst.srcAccessMask = 0;
        to_dst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_dst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        to_dst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_dst.srcQueueFamilyIndex = to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        to_dst.image = image;
        to_dst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        // From the transfer stage, the one the acquire semaphore is waited at, so the layout change follows it.
        vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                                nullptr, 1, &to_dst);
        const VkImageSubresourceLayers layer{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        if (frame->size.width == surface->extent.width && frame->size.height == surface->extent.height &&
            frame->vk_format == surface->format)
        {
            VkImageCopy copy{layer, {0, 0, 0}, layer, {0, 0, 0}, {surface->extent.width, surface->extent.height, 1}};
            vk.vkCmdCopyImage(cmd, frame->image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        }
        else
        {
            VkImageBlit blit{};
            blit.srcSubresource = blit.dstSubresource = layer;
            blit.srcOffsets[1] = {static_cast<int32_t>(frame->size.width), static_cast<int32_t>(frame->size.height), 1};
            blit.dstOffsets[1] = {static_cast<int32_t>(surface->extent.width), static_cast<int32_t>(surface->extent.height), 1};
            vk.vkCmdBlitImage(cmd, frame->image, VK_IMAGE_LAYOUT_GENERAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1,
                              &blit, VK_FILTER_LINEAR);
        }
        VkImageMemoryBarrier to_present = to_dst;
        to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        to_present.dstAccessMask = 0;
        to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                                nullptr, 1, &to_present);
        const uint64_t serial = device->submit({}, surface->acquired[k], surface->rendered[index]);
        frame->last_use = serial;
        surface->acquired_free_at[k] = serial;
        surface->next_acquire = (k + 1) % surface->acquired.size();

        VkPresentInfoKHR pi{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &surface->rendered[index];
        pi.swapchainCount = 1;
        pi.pSwapchains = &surface->swapchain;
        pi.pImageIndices = &index;
        r = vk.vkQueuePresentKHR(device->vk_queue, &pi);
        if (r == VK_ERROR_OUT_OF_DATE_KHR)
            surface->last = WGPUSurfaceGetCurrentTextureStatus_Outdated;
        else if (r == VK_SUBOPTIMAL_KHR)
            surface->last = WGPUSurfaceGetCurrentTextureStatus_SuccessSuboptimal;
        else if (r != VK_SUCCESS)
            surface->last = WGPUSurfaceGetCurrentTextureStatus_Lost;
        if (r >= VK_SUCCESS && surface->display_extent.width != 0)
            hide_splash_screen();
    }
    device->adapter->instance->fire_due(false);
    return WGPUStatus_Success;
}

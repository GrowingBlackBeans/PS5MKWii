/*
 * PS5MKWii WebGPU layer: textures, views, samplers, and the texture copies (buffer to texture, texture to buffer,
 * texture to texture, QueueWriteTexture).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every texture is in VK_IMAGE_LAYOUT_GENERAL from creation on (see WGPUTextureImpl in internal.hpp), cleared to zero
 * in the device's own commands ahead of the next submit, as WebGPU promises new textures read as zero. Samplers are
 * cached by their settings: Vulkan limits how many may exist, and identical requests are common.
 */
#include "internal.hpp"

#include <algorithm>
#include <cstring>

using namespace ps5wgpu;

// ---- formats: the ones aurora uses (ps5/webgpu/map.tsv, wgpuDeviceCreateTexture) ----
namespace
{
constexpr VkImageAspectFlags kColor = VK_IMAGE_ASPECT_COLOR_BIT;
const FormatInfo kFormats[] = {
    {WGPUTextureFormat_R8Unorm, VK_FORMAT_R8_UNORM, 1, 1, 1, kColor},
    {WGPUTextureFormat_RG8Unorm, VK_FORMAT_R8G8_UNORM, 2, 1, 1, kColor},
    {WGPUTextureFormat_R16Sint, VK_FORMAT_R16_SINT, 2, 1, 1, kColor},
    {WGPUTextureFormat_R32Float, VK_FORMAT_R32_SFLOAT, 4, 1, 1, kColor},
    {WGPUTextureFormat_RGBA8Unorm, VK_FORMAT_R8G8B8A8_UNORM, 4, 1, 1, kColor},
    {WGPUTextureFormat_RGBA8UnormSrgb, VK_FORMAT_R8G8B8A8_SRGB, 4, 1, 1, kColor},
    {WGPUTextureFormat_BGRA8Unorm, VK_FORMAT_B8G8R8A8_UNORM, 4, 1, 1, kColor},
    {WGPUTextureFormat_BGRA8UnormSrgb, VK_FORMAT_B8G8R8A8_SRGB, 4, 1, 1, kColor},
    {WGPUTextureFormat_RGB10A2Unorm, VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 1, 1, kColor},
    {WGPUTextureFormat_Depth32Float, VK_FORMAT_D32_SFLOAT, 4, 1, 1, VK_IMAGE_ASPECT_DEPTH_BIT},
    // Made as the device allows: see vk_format.
    {WGPUTextureFormat_Depth24Plus, VK_FORMAT_D32_SFLOAT, 4, 1, 1, VK_IMAGE_ASPECT_DEPTH_BIT},
    {WGPUTextureFormat_Stencil8, VK_FORMAT_S8_UINT, 1, 1, 1, VK_IMAGE_ASPECT_STENCIL_BIT},
    {WGPUTextureFormat_BC1RGBAUnorm, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, 8, 4, 4, kColor},
    {WGPUTextureFormat_BC1RGBAUnormSrgb, VK_FORMAT_BC1_RGBA_SRGB_BLOCK, 8, 4, 4, kColor},
    {WGPUTextureFormat_BC2RGBAUnorm, VK_FORMAT_BC2_UNORM_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC2RGBAUnormSrgb, VK_FORMAT_BC2_SRGB_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC3RGBAUnorm, VK_FORMAT_BC3_UNORM_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC3RGBAUnormSrgb, VK_FORMAT_BC3_SRGB_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC4RUnorm, VK_FORMAT_BC4_UNORM_BLOCK, 8, 4, 4, kColor},
    {WGPUTextureFormat_BC4RSnorm, VK_FORMAT_BC4_SNORM_BLOCK, 8, 4, 4, kColor},
    {WGPUTextureFormat_BC5RGUnorm, VK_FORMAT_BC5_UNORM_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC5RGSnorm, VK_FORMAT_BC5_SNORM_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC6HRGBUfloat, VK_FORMAT_BC6H_UFLOAT_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC6HRGBFloat, VK_FORMAT_BC6H_SFLOAT_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC7RGBAUnorm, VK_FORMAT_BC7_UNORM_BLOCK, 16, 4, 4, kColor},
    {WGPUTextureFormat_BC7RGBAUnormSrgb, VK_FORMAT_BC7_SRGB_BLOCK, 16, 4, 4, kColor},
};

bool supports(WGPUDeviceImpl *device, VkFormat format, VkFormatFeatureFlags needed)
{
    VkFormatProperties props{};
    device->adapter->instance->vk.vkGetPhysicalDeviceFormatProperties(device->adapter->physical, format, &props);
    return (props.optimalTilingFeatures & needed) == needed;
}

VkImageAspectFlags vk_aspects(VkFormat format)
{
    switch (format)
    {
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_S8_UINT:
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    case VK_FORMAT_D24_UNORM_S8_UINT:
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

bool compressed(const FormatInfo *info)
{
    return info->block_w > 1;
}

uint32_t mip_extent(uint32_t size, uint32_t mip)
{
    return std::max(1u, size >> mip);
}
} // namespace

const FormatInfo *ps5wgpu::format_info(WGPUTextureFormat format)
{
    for (const FormatInfo &f : kFormats)
        if (f.format == format)
            return &f;
    return nullptr;
}

VkFormat ps5wgpu::vk_format(WGPUDeviceImpl *device, WGPUTextureFormat format)
{
    const FormatInfo *info = format_info(format);
    if (info == nullptr)
        return VK_FORMAT_UNDEFINED;
    constexpr VkFormatFeatureFlags depth = VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (format == WGPUTextureFormat_Depth24Plus) // any depth of at least 24 bits
    {
        for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32})
            if (supports(device, f, depth))
                return f;
        return VK_FORMAT_UNDEFINED;
    }
    if (format == WGPUTextureFormat_Stencil8) // a stencil-only format if there is one, else one with depth too
    {
        for (VkFormat f : {VK_FORMAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT})
            if (supports(device, f, depth))
                return f;
        return VK_FORMAT_UNDEFINED;
    }
    return supports(device, info->vk, VK_FORMAT_FEATURE_TRANSFER_DST_BIT) ? info->vk : VK_FORMAT_UNDEFINED;
}

// ---- textures ----
void WGPUTextureImpl::destroy_now_or_later()
{
    if (destroyed)
        return;
    destroyed = true;
    WGPUDeviceImpl *d = device.get();
    VkImage i = image;
    VkDeviceMemory m = memory;
    image = VK_NULL_HANDLE;
    memory = VK_NULL_HANDLE;
    d->bury(last_use, [d, i, m] {
        d->vk.vkDestroyImage(d->device, i, nullptr);
        d->vk.vkFreeMemory(d->device, m, nullptr);
    });
}

WGPUTextureImpl::~WGPUTextureImpl()
{
    std::lock_guard guard(device->lock);
    destroy_now_or_later();
}

extern "C" WGPUTexture wgpuDeviceCreateTexture(WGPUDevice device, WGPUTextureDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    const FormatInfo *info = format_info(descriptor->format);
    const VkFormat format = vk_format(device, descriptor->format);
    const WGPUExtent3D size = descriptor->size;
    const uint32_t mips = std::max(1u, descriptor->mipLevelCount), samples = std::max(1u, descriptor->sampleCount);
    const WGPUTextureDimension dimension =
        descriptor->dimension == WGPUTextureDimension_Undefined ? WGPUTextureDimension_2D : descriptor->dimension;
    if (info == nullptr || format == VK_FORMAT_UNDEFINED || size.width == 0 || size.height == 0 ||
        size.depthOrArrayLayers == 0 || (compressed(info) && (size.width % 4 != 0 || size.height % 4 != 0)) ||
        (samples > 1 && mips > 1))
    {
        device->error(WGPUErrorType_Validation, "CreateTexture: unsupported format, empty size, unaligned block size, "
                                                "or a multisampled texture with mips");
        return nullptr;
    }
    const bool is_depth_stencil = info->aspects != kColor;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (descriptor->usage & WGPUTextureUsage_TextureBinding)
        usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (descriptor->usage & WGPUTextureUsage_StorageBinding)
        usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    if (descriptor->usage & WGPUTextureUsage_RenderAttachment)
        usage |= is_depth_stencil ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = dimension == WGPUTextureDimension_1D   ? VK_IMAGE_TYPE_1D
                   : dimension == WGPUTextureDimension_3D ? VK_IMAGE_TYPE_3D
                                                          : VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {size.width, size.height, dimension == WGPUTextureDimension_3D ? size.depthOrArrayLayers : 1};
    ci.mipLevels = mips;
    ci.arrayLayers = dimension == WGPUTextureDimension_3D ? 1 : size.depthOrArrayLayers;
    ci.samples = static_cast<VkSampleCountFlagBits>(samples);
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (descriptor->viewFormatCount > 0) // views in another format (an sRGB view of a linear texture)
        ci.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    if (dimension == WGPUTextureDimension_2D && size.width == size.height && size.depthOrArrayLayers >= 6)
        ci.flags |= VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;

    auto *t = new WGPUTextureImpl;
    t->device = Ref<WGPUDeviceImpl>(device);
    if (device->vk.vkCreateImage(device->device, &ci, nullptr, &t->image) != VK_SUCCESS)
    {
        t->destroyed = true;
        release(t);
        device->error(WGPUErrorType_OutOfMemory, "CreateTexture: vkCreateImage failed");
        return nullptr;
    }
    VkMemoryRequirements req{};
    device->vk.vkGetImageMemoryRequirements(device->device, t->image, &req);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = device->memory_type(req.memoryTypeBits, 0, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (alloc.memoryTypeIndex == UINT32_MAX ||
        device->vk.vkAllocateMemory(device->device, &alloc, nullptr, &t->memory) != VK_SUCCESS)
    {
        release(t);
        device->error(WGPUErrorType_OutOfMemory, "CreateTexture: no memory");
        return nullptr;
    }
    device->vk.vkBindImageMemory(device->device, t->image, t->memory, 0);
    t->vk_format = format;
    t->info = info;
    t->format = descriptor->format;
    t->dimension = dimension;
    t->size = size;
    t->mips = mips;
    t->samples = samples;
    t->usage = descriptor->usage;

    // Into GENERAL for good, then cleared to zero, ahead of the next submit.
    VkCommandBuffer cmd = device->begin_pending();
    const VkImageAspectFlags aspects = vk_aspects(format);
    VkImageSubresourceRange all{aspects, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkImageMemoryBarrier to_general{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    to_general.srcAccessMask = 0;
    to_general.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    to_general.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_general.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    to_general.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_general.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_general.image = t->image;
    to_general.subresourceRange = all;
    device->vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                                    nullptr, 0, nullptr, 1, &to_general);
    if (compressed(info))
    {
        // Block formats cannot be cleared: zeros are copied in, every mip and layer.
        uint64_t total = 0;
        for (uint32_t m = 0; m < mips; ++m)
            total += uint64_t{(mip_extent(size.width, m) + 3) / 4} * ((mip_extent(size.height, m) + 3) / 4) *
                     info->block_bytes * ci.arrayLayers * ci.extent.depth;
        VkBufferMemory zeros;
        if (make_buffer(device, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, zeros))
        {
            std::memset(zeros.mapped, 0, static_cast<size_t>(total));
            std::vector<VkBufferImageCopy> regions;
            uint64_t offset = 0;
            for (uint32_t m = 0; m < mips; ++m)
            {
                VkBufferImageCopy r{};
                r.bufferOffset = offset;
                r.imageSubresource = {kColor, m, 0, ci.arrayLayers};
                r.imageExtent = {mip_extent(size.width, m), mip_extent(size.height, m), std::max(1u, ci.extent.depth >> m)};
                regions.push_back(r);
                offset += uint64_t{(r.imageExtent.width + 3) / 4} * ((r.imageExtent.height + 3) / 4) * info->block_bytes *
                          ci.arrayLayers * r.imageExtent.depth;
            }
            full_barrier(device->vk, cmd);
            device->vk.vkCmdCopyBufferToImage(cmd, zeros.buffer, t->image, VK_IMAGE_LAYOUT_GENERAL,
                                              static_cast<uint32_t>(regions.size()), regions.data());
            device->bury(device->submitted + 1, [device, zeros]() mutable { free_buffer(device, zeros); });
        }
    }
    else if (aspects == kColor)
    {
        const VkClearColorValue zero{};
        device->vk.vkCmdClearColorImage(cmd, t->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    }
    else
    {
        const VkClearDepthStencilValue zero{0.0f, 0};
        device->vk.vkCmdClearDepthStencilImage(cmd, t->image, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    }
    t->last_use = device->submitted + 1;
    return t;
}

extern "C" void wgpuTextureAddRef(WGPUTexture texture)
{
    add_ref(texture);
}
extern "C" void wgpuTextureRelease(WGPUTexture texture)
{
    release(texture);
}
extern "C" void wgpuTextureDestroy(WGPUTexture texture)
{
    std::lock_guard guard(texture->device->lock);
    texture->destroy_now_or_later();
}
extern "C" uint32_t wgpuTextureGetWidth(WGPUTexture texture)
{
    return texture->size.width;
}
extern "C" uint32_t wgpuTextureGetHeight(WGPUTexture texture)
{
    return texture->size.height;
}
extern "C" WGPUTextureFormat wgpuTextureGetFormat(WGPUTexture texture)
{
    return texture->format;
}

// ---- views ----
namespace
{
VkComponentSwizzle vk_swizzle(WGPUComponentSwizzle s, VkComponentSwizzle identity)
{
    switch (s)
    {
    case WGPUComponentSwizzle_Zero:
        return VK_COMPONENT_SWIZZLE_ZERO;
    case WGPUComponentSwizzle_One:
        return VK_COMPONENT_SWIZZLE_ONE;
    case WGPUComponentSwizzle_R:
        return VK_COMPONENT_SWIZZLE_R;
    case WGPUComponentSwizzle_G:
        return VK_COMPONENT_SWIZZLE_G;
    case WGPUComponentSwizzle_B:
        return VK_COMPONENT_SWIZZLE_B;
    case WGPUComponentSwizzle_A:
        return VK_COMPONENT_SWIZZLE_A;
    default:
        return identity;
    }
}
} // namespace

WGPUTextureViewImpl::~WGPUTextureViewImpl()
{
    WGPUDeviceImpl *d = texture->device.get();
    std::lock_guard guard(d->lock);
    VkImageView v = view, a = attachment != view ? attachment : VK_NULL_HANDLE;
    // Released once the GPU is done with the texture (a view is used where its texture is).
    d->bury(std::max(last_use, texture->last_use), [d, v, a] {
        d->vk.vkDestroyImageView(d->device, v, nullptr);
        d->vk.vkDestroyImageView(d->device, a, nullptr);
    });
}

extern "C" WGPUTextureView wgpuTextureCreateView(WGPUTexture texture, WGPUTextureViewDescriptor const *descriptor)
{
    WGPUDeviceImpl *device = texture->device.get();
    std::lock_guard guard(device->lock);
    WGPUTextureViewDescriptor d{};
    if (descriptor != nullptr)
        d = *descriptor;
    const WGPUTextureFormat format = d.format == WGPUTextureFormat_Undefined ? texture->format : d.format;
    const uint32_t layers_total = texture->dimension == WGPUTextureDimension_3D ? 1 : texture->size.depthOrArrayLayers;
    const uint32_t mips = d.mipLevelCount == 0 || d.mipLevelCount == UINT32_MAX ? texture->mips - d.baseMipLevel : d.mipLevelCount;
    const uint32_t layers =
        d.arrayLayerCount == 0 || d.arrayLayerCount == UINT32_MAX ? layers_total - d.baseArrayLayer : d.arrayLayerCount;
    WGPUTextureViewDimension dim = d.dimension;
    if (dim == WGPUTextureViewDimension_Undefined)
        dim = texture->dimension == WGPUTextureDimension_1D   ? WGPUTextureViewDimension_1D
              : texture->dimension == WGPUTextureDimension_3D ? WGPUTextureViewDimension_3D
              : layers > 1                                    ? WGPUTextureViewDimension_2DArray
                                                              : WGPUTextureViewDimension_2D;
    const FormatInfo *info = format_info(format);
    if (texture->destroyed || info == nullptr || d.baseMipLevel + mips > texture->mips ||
        d.baseArrayLayer + layers > layers_total || mips == 0 || layers == 0)
    {
        device->error(WGPUErrorType_Validation, "CreateView: destroyed texture, bad format, or a range outside the texture");
        return nullptr;
    }
    VkImageAspectFlags aspects = vk_aspects(texture->vk_format);
    if (d.aspect == WGPUTextureAspect_DepthOnly)
        aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
    else if (d.aspect == WGPUTextureAspect_StencilOnly || texture->format == WGPUTextureFormat_Stencil8)
        aspects = VK_IMAGE_ASPECT_STENCIL_BIT;
    else if (aspects == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT))
        aspects = VK_IMAGE_ASPECT_DEPTH_BIT; // a sampled view of a combined format reads one aspect

    VkImageViewCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    ci.image = texture->image;
    switch (dim)
    {
    case WGPUTextureViewDimension_1D:
        ci.viewType = VK_IMAGE_VIEW_TYPE_1D;
        break;
    case WGPUTextureViewDimension_2DArray:
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        break;
    case WGPUTextureViewDimension_Cube:
        ci.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
        break;
    case WGPUTextureViewDimension_CubeArray:
        ci.viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
        break;
    case WGPUTextureViewDimension_3D:
        ci.viewType = VK_IMAGE_VIEW_TYPE_3D;
        break;
    default:
        ci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        break;
    }
    ci.format = format == texture->format ? texture->vk_format : vk_format(device, format);
    // aurora's TextureComponentSwizzle: a chained swizzle, which Vulkan views take as they are.
    for (const WGPUChainedStruct *c = d.nextInChain; c != nullptr; c = c->next)
        if (c->sType == WGPUSType_TextureComponentSwizzleDescriptor)
        {
            const auto *sw = reinterpret_cast<const WGPUTextureComponentSwizzleDescriptor *>(c);
            ci.components = {vk_swizzle(sw->swizzle.r, VK_COMPONENT_SWIZZLE_IDENTITY),
                             vk_swizzle(sw->swizzle.g, VK_COMPONENT_SWIZZLE_IDENTITY),
                             vk_swizzle(sw->swizzle.b, VK_COMPONENT_SWIZZLE_IDENTITY),
                             vk_swizzle(sw->swizzle.a, VK_COMPONENT_SWIZZLE_IDENTITY)};
        }
    ci.subresourceRange = {aspects, d.baseMipLevel, mips, d.baseArrayLayer, layers};
    auto *v = new WGPUTextureViewImpl;
    v->texture = Ref<WGPUTextureImpl>(texture);
    if (device->vk.vkCreateImageView(device->device, &ci, nullptr, &v->view) != VK_SUCCESS)
    {
        device->error(WGPUErrorType_Validation, "CreateView: vkCreateImageView failed");
        v->view = VK_NULL_HANDLE;
        release(v);
        return nullptr;
    }
    v->format = format;
    v->aspects = aspects;
    v->base_mip = d.baseMipLevel;
    v->mips = mips;
    v->base_layer = d.baseArrayLayer;
    v->layers = layers;
    v->attachment = v->view;
    const VkImageAspectFlags all = vk_aspects(texture->vk_format);
    if ((texture->usage & WGPUTextureUsage_RenderAttachment) && aspects != all)
    {
        VkImageViewCreateInfo ai = ci;
        ai.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ai.components = {};
        ai.subresourceRange = {all, d.baseMipLevel, 1, d.baseArrayLayer, 1};
        if (device->vk.vkCreateImageView(device->device, &ai, nullptr, &v->attachment) != VK_SUCCESS)
            v->attachment = v->view;
    }
    return v;
}

extern "C" void wgpuTextureViewAddRef(WGPUTextureView view)
{
    add_ref(view);
}
extern "C" void wgpuTextureViewRelease(WGPUTextureView view)
{
    release(view);
}

// ---- samplers: one VkSampler per distinct setting ----
namespace
{
VkSamplerAddressMode vk_address(WGPUAddressMode m)
{
    switch (m)
    {
    case WGPUAddressMode_Repeat:
        return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    case WGPUAddressMode_MirrorRepeat:
        return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    default:
        return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

VkCompareOp vk_compare(WGPUCompareFunction f)
{
    switch (f)
    {
    case WGPUCompareFunction_Never:
        return VK_COMPARE_OP_NEVER;
    case WGPUCompareFunction_Less:
        return VK_COMPARE_OP_LESS;
    case WGPUCompareFunction_Equal:
        return VK_COMPARE_OP_EQUAL;
    case WGPUCompareFunction_LessEqual:
        return VK_COMPARE_OP_LESS_OR_EQUAL;
    case WGPUCompareFunction_Greater:
        return VK_COMPARE_OP_GREATER;
    case WGPUCompareFunction_NotEqual:
        return VK_COMPARE_OP_NOT_EQUAL;
    case WGPUCompareFunction_GreaterEqual:
        return VK_COMPARE_OP_GREATER_OR_EQUAL;
    default:
        return VK_COMPARE_OP_ALWAYS;
    }
}
} // namespace

extern "C" WGPUSampler wgpuDeviceCreateSampler(WGPUDevice device, WGPUSamplerDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    WGPUSamplerDescriptor d{};
    d.addressModeU = d.addressModeV = d.addressModeW = WGPUAddressMode_ClampToEdge;
    d.magFilter = d.minFilter = WGPUFilterMode_Nearest;
    d.mipmapFilter = WGPUMipmapFilterMode_Nearest;
    d.lodMaxClamp = 32.0f;
    d.maxAnisotropy = 1;
    if (descriptor != nullptr)
        d = *descriptor;
    const bool linear_all = d.magFilter == WGPUFilterMode_Linear && d.minFilter == WGPUFilterMode_Linear &&
                            d.mipmapFilter == WGPUMipmapFilterMode_Linear;
    if (d.lodMinClamp < 0 || d.lodMaxClamp < d.lodMinClamp || d.maxAnisotropy == 0 || (d.maxAnisotropy > 1 && !linear_all))
    {
        device->error(WGPUErrorType_Validation, "CreateSampler: bad LOD clamps or anisotropy without linear filtering");
        return nullptr;
    }
    char key[160];
    std::snprintf(key, sizeof(key), "%d %d %d %d %d %d %a %a %d %u", d.addressModeU, d.addressModeV, d.addressModeW,
                  d.magFilter, d.minFilter, d.mipmapFilter, static_cast<double>(d.lodMinClamp),
                  static_cast<double>(d.lodMaxClamp), d.compare, unsigned{d.maxAnisotropy});
    VkSampler &cached = device->samplers[key];
    if (cached == VK_NULL_HANDLE)
    {
        VkSamplerCreateInfo ci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        ci.magFilter = d.magFilter == WGPUFilterMode_Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.minFilter = d.minFilter == WGPUFilterMode_Linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        ci.mipmapMode =
            d.mipmapFilter == WGPUMipmapFilterMode_Linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
        ci.addressModeU = vk_address(d.addressModeU);
        ci.addressModeV = vk_address(d.addressModeV);
        ci.addressModeW = vk_address(d.addressModeW);
        ci.minLod = d.lodMinClamp;
        ci.maxLod = d.lodMaxClamp;
        const float max_aniso = device->adapter->properties.limits.maxSamplerAnisotropy;
        ci.anisotropyEnable = d.maxAnisotropy > 1 && device->adapter->features.samplerAnisotropy ? VK_TRUE : VK_FALSE;
        ci.maxAnisotropy = std::min(static_cast<float>(d.maxAnisotropy), max_aniso);
        ci.compareEnable = d.compare != WGPUCompareFunction_Undefined ? VK_TRUE : VK_FALSE;
        ci.compareOp = vk_compare(d.compare);
        ci.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
        if (device->vk.vkCreateSampler(device->device, &ci, nullptr, &cached) != VK_SUCCESS)
        {
            device->samplers.erase(key);
            device->error(WGPUErrorType_OutOfMemory, "CreateSampler: vkCreateSampler failed");
            return nullptr;
        }
    }
    auto *s = new WGPUSamplerImpl;
    s->device = Ref<WGPUDeviceImpl>(device);
    s->sampler = cached;
    return s;
}

extern "C" void wgpuSamplerAddRef(WGPUSampler sampler)
{
    add_ref(sampler);
}
extern "C" void wgpuSamplerRelease(WGPUSampler sampler)
{
    release(sampler);
}

// ---- copies ----
namespace
{
VkImageAspectFlags copy_aspect(const WGPUTextureImpl *t, WGPUTextureAspect aspect)
{
    if (aspect == WGPUTextureAspect_DepthOnly)
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    if (aspect == WGPUTextureAspect_StencilOnly || t->format == WGPUTextureFormat_Stencil8)
        return VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkImageAspectFlags all = vk_aspects(t->vk_format);
    return all == (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) ? VK_IMAGE_ASPECT_DEPTH_BIT : all;
}

// The texture side of a copy, checked against the mip's size and the format's blocks.
bool texture_region(const WGPUTexelCopyTextureInfo &t, const WGPUExtent3D &e, VkImageSubresourceLayers &sub,
                    VkOffset3D &offset, VkExtent3D &extent)
{
    const WGPUTextureImpl *tex = t.texture;
    if (tex == nullptr || tex->destroyed || t.mipLevel >= tex->mips)
        return false;
    const uint32_t w = mip_extent(tex->size.width, t.mipLevel), h = mip_extent(tex->size.height, t.mipLevel);
    const bool is3d = tex->dimension == WGPUTextureDimension_3D;
    const uint32_t depth = is3d ? mip_extent(tex->size.depthOrArrayLayers, t.mipLevel) : tex->size.depthOrArrayLayers;
    const FormatInfo *info = tex->info;
    // A block format's copy covers whole blocks; a mip smaller than a block counts as one block.
    const uint32_t padded_w = (w + info->block_w - 1) / info->block_w * info->block_w;
    const uint32_t padded_h = (h + info->block_h - 1) / info->block_h * info->block_h;
    if (t.origin.x % info->block_w != 0 || t.origin.y % info->block_h != 0 || e.width % info->block_w != 0 ||
        e.height % info->block_h != 0 || t.origin.x + e.width > padded_w || t.origin.y + e.height > padded_h ||
        t.origin.z + e.depthOrArrayLayers > depth)
        return false;
    sub = {copy_aspect(tex, t.aspect), t.mipLevel, is3d ? 0 : t.origin.z, is3d ? 1 : e.depthOrArrayLayers};
    offset = {static_cast<int32_t>(t.origin.x), static_cast<int32_t>(t.origin.y), static_cast<int32_t>(is3d ? t.origin.z : 0)};
    // Vulkan takes the real (unpadded) extent at the edge of a small mip: a block copy that reaches the padded edge
    // stops at the mip's real edge.
    extent = {std::min(e.width, w > t.origin.x ? w - t.origin.x : 0u), std::min(e.height, h > t.origin.y ? h - t.origin.y : 0u),
              is3d ? e.depthOrArrayLayers : 1};
    return true;
}

// The buffer side: bytes per row and rows per image as WebGPU gives them, checked to fit in the buffer.
bool buffer_region(const WGPUTexelCopyBufferLayout &l, uint64_t buffer_size, const FormatInfo *info, const WGPUExtent3D &e,
                   bool row_256, VkBufferImageCopy &r)
{
    const uint64_t blocks_w = e.width / info->block_w, blocks_h = e.height / info->block_h;
    const uint64_t row_bytes = blocks_w * info->block_bytes;
    const bool many_rows = blocks_h > 1 || e.depthOrArrayLayers > 1;
    const uint64_t bytes_per_row = l.bytesPerRow == UINT32_MAX ? row_bytes : l.bytesPerRow;
    const uint64_t rows_per_image = l.rowsPerImage == UINT32_MAX ? blocks_h : l.rowsPerImage;
    if ((l.bytesPerRow == UINT32_MAX && many_rows) || bytes_per_row < row_bytes || rows_per_image < blocks_h ||
        (row_256 && l.bytesPerRow != UINT32_MAX && l.bytesPerRow % 256 != 0) || l.offset % info->block_bytes != 0 ||
        bytes_per_row % info->block_bytes != 0)
        return false;
    const uint64_t needed = e.width == 0 || e.height == 0 || e.depthOrArrayLayers == 0
                                ? 0
                                : bytes_per_row * rows_per_image * (e.depthOrArrayLayers - 1) +
                                      bytes_per_row * (blocks_h - 1) + row_bytes;
    if (l.offset > buffer_size || needed > buffer_size - l.offset)
        return false;
    r.bufferOffset = l.offset;
    r.bufferRowLength = static_cast<uint32_t>(bytes_per_row / info->block_bytes * info->block_w);
    r.bufferImageHeight = static_cast<uint32_t>(rows_per_image * info->block_h);
    return true;
}

void record_use(WGPUCommandEncoderImpl *e, WGPUBufferImpl *b, WGPUTextureImpl *t1, WGPUTextureImpl *t2 = nullptr)
{
    if (b != nullptr)
        e->buffers.emplace_back(b);
    if (t1 != nullptr)
        e->textures.emplace_back(t1);
    if (t2 != nullptr)
        e->textures.emplace_back(t2);
}
} // namespace

extern "C" void wgpuCommandEncoderCopyBufferToTexture(WGPUCommandEncoder encoder, WGPUTexelCopyBufferInfo const *source,
                                                      WGPUTexelCopyTextureInfo const *destination, WGPUExtent3D const *copySize)
{
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    VkBufferImageCopy r{};
    WGPUBufferImpl *b = source->buffer;
    WGPUTextureImpl *t = destination->texture;
    if (encoder->finished || encoder->in_pass || b == nullptr || b->destroyed || !(b->usage & WGPUBufferUsage_CopySrc) || t == nullptr ||
        !(t->usage & WGPUTextureUsage_CopyDst) ||
        !texture_region(*destination, *copySize, r.imageSubresource, r.imageOffset, r.imageExtent) ||
        !buffer_region(source->layout, b->size, t->info, *copySize, true, r))
    {
        device->error(WGPUErrorType_Validation, "CopyBufferToTexture: invalid buffer, texture, usage, layout or range");
        return;
    }
    if (copySize->width == 0 || copySize->height == 0 || copySize->depthOrArrayLayers == 0)
        return;
    full_barrier(device->vk, encoder->cmd);
    device->vk.vkCmdCopyBufferToImage(encoder->cmd, b->buffer, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    record_use(encoder, b, t);
}

extern "C" void wgpuCommandEncoderCopyTextureToBuffer(WGPUCommandEncoder encoder, WGPUTexelCopyTextureInfo const *source,
                                                      WGPUTexelCopyBufferInfo const *destination, WGPUExtent3D const *copySize)
{
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    VkBufferImageCopy r{};
    WGPUBufferImpl *b = destination->buffer;
    WGPUTextureImpl *t = source->texture;
    if (encoder->finished || encoder->in_pass || b == nullptr || b->destroyed || !(b->usage & WGPUBufferUsage_CopyDst) || t == nullptr ||
        !(t->usage & WGPUTextureUsage_CopySrc) || t->samples > 1 ||
        !texture_region(*source, *copySize, r.imageSubresource, r.imageOffset, r.imageExtent) ||
        !buffer_region(destination->layout, b->size, t->info, *copySize, true, r))
    {
        device->error(WGPUErrorType_Validation, "CopyTextureToBuffer: invalid buffer, texture, usage, layout or range");
        return;
    }
    if (copySize->width == 0 || copySize->height == 0 || copySize->depthOrArrayLayers == 0)
        return;
    full_barrier(device->vk, encoder->cmd);
    device->vk.vkCmdCopyImageToBuffer(encoder->cmd, t->image, VK_IMAGE_LAYOUT_GENERAL, b->buffer, 1, &r);
    record_use(encoder, b, t);
}

extern "C" void wgpuCommandEncoderCopyTextureToTexture(WGPUCommandEncoder encoder, WGPUTexelCopyTextureInfo const *source,
                                                       WGPUTexelCopyTextureInfo const *destination, WGPUExtent3D const *copySize)
{
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    VkImageCopy r{};
    VkExtent3D dst_extent{};
    VkImageSubresourceLayers dst_sub{};
    VkOffset3D dst_offset{};
    WGPUTextureImpl *s = source->texture, *d = destination->texture;
    if (encoder->finished || encoder->in_pass || s == nullptr || d == nullptr || !(s->usage & WGPUTextureUsage_CopySrc) ||
        !(d->usage & WGPUTextureUsage_CopyDst) || s->samples != d->samples ||
        s->info->block_bytes != d->info->block_bytes ||
        !texture_region(*source, *copySize, r.srcSubresource, r.srcOffset, r.extent) ||
        !texture_region(*destination, *copySize, dst_sub, dst_offset, dst_extent))
    {
        device->error(WGPUErrorType_Validation, "CopyTextureToTexture: invalid textures, usage, formats or range");
        return;
    }
    if (copySize->width == 0 || copySize->height == 0 || copySize->depthOrArrayLayers == 0)
        return;
    r.dstSubresource = dst_sub;
    r.dstOffset = dst_offset;
    full_barrier(device->vk, encoder->cmd);
    device->vk.vkCmdCopyImage(encoder->cmd, s->image, VK_IMAGE_LAYOUT_GENERAL, d->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    record_use(encoder, nullptr, s, d);
}

extern "C" void wgpuQueueWriteTexture(WGPUQueue queue, WGPUTexelCopyTextureInfo const *destination, void const *data,
                                      size_t dataSize, WGPUTexelCopyBufferLayout const *dataLayout, WGPUExtent3D const *writeSize)
{
    WGPUDeviceImpl *device = queue->device.get();
    std::lock_guard guard(device->lock);
    VkBufferImageCopy r{};
    WGPUTextureImpl *t = destination->texture;
    if (t == nullptr || !(t->usage & WGPUTextureUsage_CopyDst) || t->samples > 1 ||
        !texture_region(*destination, *writeSize, r.imageSubresource, r.imageOffset, r.imageExtent) ||
        !buffer_region(*dataLayout, dataSize, t->info, *writeSize, false, r))
    {
        device->error(WGPUErrorType_Validation, "WriteTexture: invalid texture, usage, layout or range");
        return;
    }
    if (writeSize->width == 0 || writeSize->height == 0 || writeSize->depthOrArrayLayers == 0)
        return;
    // Repacked tightly into a staging buffer: WriteTexture's rows need not be aligned as Vulkan copies want them.
    const FormatInfo *info = t->info;
    const uint64_t row_bytes = uint64_t{writeSize->width / info->block_w} * info->block_bytes;
    const uint64_t rows = writeSize->height / info->block_h;
    const uint64_t bytes_per_row = dataLayout->bytesPerRow == UINT32_MAX ? row_bytes : dataLayout->bytesPerRow;
    const uint64_t rows_per_image = dataLayout->rowsPerImage == UINT32_MAX ? rows : dataLayout->rowsPerImage;
    const uint64_t total = row_bytes * rows * writeSize->depthOrArrayLayers;
    VkBufferMemory staging;
    if (!make_buffer(device, total, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                     VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, staging))
    {
        device->error(WGPUErrorType_OutOfMemory, "WriteTexture: no memory for staging");
        return;
    }
    const auto *src = static_cast<const uint8_t *>(data) + dataLayout->offset;
    for (uint32_t z = 0; z < writeSize->depthOrArrayLayers; ++z)
        for (uint64_t y = 0; y < rows; ++y)
            std::memcpy(staging.mapped + (z * rows + y) * row_bytes, src + z * bytes_per_row * rows_per_image + y * bytes_per_row,
                        static_cast<size_t>(row_bytes));
    if (!staging.coherent)
    {
        VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
        range.memory = staging.memory;
        range.size = VK_WHOLE_SIZE;
        device->vk.vkFlushMappedMemoryRanges(device->device, 1, &range);
    }
    r.bufferOffset = 0;
    r.bufferRowLength = 0; // tight
    r.bufferImageHeight = 0;
    VkCommandBuffer cmd = device->begin_pending();
    full_barrier(device->vk, cmd);
    device->vk.vkCmdCopyBufferToImage(cmd, staging.buffer, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    const uint64_t serial = device->submitted + 1;
    t->last_use = serial;
    device->bury(serial, [device, staging]() mutable { free_buffer(device, staging); });
}

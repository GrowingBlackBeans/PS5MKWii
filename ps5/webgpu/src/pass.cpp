/*
 * PS5MKWii WebGPU layer: render passes, on Vulkan 1.3's dynamic rendering.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A render pass begins rendering straight onto its texture views (every image stays in the GENERAL layout). The y axis
 * is flipped with a negative viewport height (core since Vulkan 1.1), as Dawn's Vulkan backend does, so WebGPU's
 * clip space (y up) lands the right way up in Vulkan's framebuffer (y down), with front faces unchanged.
 */
#include "internal.hpp"

#include <cstdio>

#include <algorithm>
#include <cstring>

using namespace ps5wgpu;

namespace
{
VkImageAspectFlags format_aspects(VkFormat f)
{
    switch (f)
    {
    case VK_FORMAT_D32_SFLOAT:
    case VK_FORMAT_X8_D24_UNORM_PACK32:
    case VK_FORMAT_D16_UNORM:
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

VkAttachmentLoadOp vk_load(WGPULoadOp op)
{
    return op == WGPULoadOp_Clear ? VK_ATTACHMENT_LOAD_OP_CLEAR
           : op == WGPULoadOp_Load ? VK_ATTACHMENT_LOAD_OP_LOAD
                                   : VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

VkAttachmentStoreOp vk_store(WGPUStoreOp op)
{
    return op == WGPUStoreOp_Store ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
}

bool integer_format(VkFormat f)
{
    return f == VK_FORMAT_R16_SINT || f == VK_FORMAT_R8_UINT || f == VK_FORMAT_R8_SINT || f == VK_FORMAT_R32_UINT ||
           f == VK_FORMAT_R32_SINT;
}

// The viewport WebGPU means, in Vulkan terms: the same rectangle, y flipped.
void set_viewport(const Vk &vk, VkCommandBuffer cmd, float x, float y, float w, float h, float min_depth, float max_depth)
{
    const VkViewport v{x, y + h, w, -h, min_depth, max_depth};
    vk.vkCmdSetViewport(cmd, 0, 1, &v);
}

// aurora works out depths with fast-math, so the usual full clear (0xFFFFFF) comes as -6e-8 rather than 0 (21 Dec 2026,
// scripts/frame_loop_check.sh). A PC never notices: release aurora turns Dawn's validation off. Vulkan does not allow it, so
// a depth within rounding error of 0..1 is brought back into it; anything further out is still an error.
float near_unit(float depth)
{
    constexpr float rounding = 1e-6f;
    return depth < -rounding || depth > 1.0f + rounding ? depth : std::clamp(depth, 0.0f, 1.0f);
}

// A pass's commands go to its encoder only while the pass is open.
WGPUDeviceImpl *open(WGPURenderPassEncoderImpl *pass)
{
    return pass->ended ? nullptr : pass->encoder->device.get();
}
} // namespace

extern "C" WGPURenderPassEncoder wgpuCommandEncoderBeginRenderPass(WGPUCommandEncoder encoder,
                                                                  WGPURenderPassDescriptor const *descriptor)
{
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    auto *pass = new WGPURenderPassEncoderImpl;
    pass->encoder = Ref<WGPUCommandEncoderImpl>(encoder);
    const auto fail = [&](const char *why) {
        device->error(WGPUErrorType_Validation, std::string("BeginRenderPass: ") + why);
        pass->ended = true; // an invalid pass: its commands are dropped
        return pass;
    };
    if (encoder->finished || encoder->in_pass)
        return fail("the encoder is finished or has a pass open");
    if (descriptor->occlusionQuerySet != nullptr || descriptor->timestampWrites != nullptr)
        return fail("query sets are not supported (no timestamp or occlusion features are offered)");

    std::vector<VkRenderingAttachmentInfo> colors(descriptor->colorAttachmentCount,
                                                  {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO});
    std::vector<WGPUTextureViewImpl *> used;
    uint32_t w = 0, h = 0;
    const auto size_of = [&](WGPUTextureViewImpl *v) {
        const uint32_t vw = std::max(1u, v->texture->size.width >> v->base_mip);
        const uint32_t vh = std::max(1u, v->texture->size.height >> v->base_mip);
        if (w == 0)
        {
            w = vw;
            h = vh;
        }
        return vw == w && vh == h;
    };
    const auto attachable = [](WGPUTextureViewImpl *v) {
        return v != nullptr && !v->texture->destroyed && (v->texture->usage & WGPUTextureUsage_RenderAttachment) &&
               v->mips == 1 && v->layers == 1;
    };
    for (size_t i = 0; i < descriptor->colorAttachmentCount; ++i)
    {
        const WGPURenderPassColorAttachment &a = descriptor->colorAttachments[i];
        if (a.view == nullptr) // a gap in the targets
            continue;
        if (!attachable(a.view) || !size_of(a.view))
            return fail("a colour attachment is not a renderable single-mip view, or sizes differ");
        VkRenderingAttachmentInfo &c = colors[i];
        c.imageView = a.view->attachment;
        c.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        c.loadOp = vk_load(a.loadOp);
        c.storeOp = vk_store(a.storeOp);
        c.clearValue.color = {{static_cast<float>(a.clearValue.r), static_cast<float>(a.clearValue.g),
                               static_cast<float>(a.clearValue.b), static_cast<float>(a.clearValue.a)}};
        if (integer_format(a.view->texture->vk_format))
            c.clearValue.color.int32[0] = static_cast<int32_t>(a.clearValue.r),
            c.clearValue.color.int32[1] = static_cast<int32_t>(a.clearValue.g),
            c.clearValue.color.int32[2] = static_cast<int32_t>(a.clearValue.b),
            c.clearValue.color.int32[3] = static_cast<int32_t>(a.clearValue.a);
        used.push_back(a.view);
        if (a.resolveTarget != nullptr)
        {
            if (!attachable(a.resolveTarget) || a.view->texture->samples == 1 || a.resolveTarget->texture->samples != 1)
                return fail("a resolve target needs a multisampled attachment and a single-sampled view");
            c.resolveMode = integer_format(a.view->texture->vk_format) ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT
                                                                        : VK_RESOLVE_MODE_AVERAGE_BIT;
            c.resolveImageView = a.resolveTarget->attachment;
            c.resolveImageLayout = VK_IMAGE_LAYOUT_GENERAL;
            used.push_back(a.resolveTarget);
        }
    }

    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingAttachmentInfo stencil{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    bool has_depth = false, has_stencil = false;
    if (const WGPURenderPassDepthStencilAttachment *ds = descriptor->depthStencilAttachment)
    {
        if (!attachable(ds->view) || !size_of(ds->view))
            return fail("the depth-stencil attachment is not a renderable single-mip view, or sizes differ");
        const VkImageAspectFlags aspects = format_aspects(ds->view->texture->vk_format);
        has_depth = aspects & VK_IMAGE_ASPECT_DEPTH_BIT;
        has_stencil = aspects & VK_IMAGE_ASPECT_STENCIL_BIT;
        // A WebGPU format without depth (Stencil8 made as a combined format) still has Vulkan depth: kept as it is.
        const bool wgpu_depth = ds->view->texture->format != WGPUTextureFormat_Stencil8;
        const bool wgpu_stencil = ds->view->texture->format == WGPUTextureFormat_Stencil8;
        depth.imageView = stencil.imageView = ds->view->attachment;
        depth.imageLayout = stencil.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        const bool depth_kept = !wgpu_depth || ds->depthReadOnly;
        depth.loadOp = depth_kept ? VK_ATTACHMENT_LOAD_OP_LOAD : vk_load(ds->depthLoadOp);
        depth.storeOp = depth_kept ? VK_ATTACHMENT_STORE_OP_NONE : vk_store(ds->depthStoreOp);
        depth.clearValue.depthStencil = {near_unit(ds->depthClearValue), 0};
        const bool stencil_kept = !wgpu_stencil || ds->stencilReadOnly;
        stencil.loadOp = stencil_kept ? VK_ATTACHMENT_LOAD_OP_LOAD : vk_load(ds->stencilLoadOp);
        stencil.storeOp = stencil_kept ? VK_ATTACHMENT_STORE_OP_NONE : vk_store(ds->stencilStoreOp);
        stencil.clearValue.depthStencil = {0.0f, ds->stencilClearValue};
        used.push_back(ds->view);
    }
    if (w == 0)
        return fail("no attachment");

    encoder->in_pass = true;
    pass->width = w;
    pass->height = h;
    pass->bindings.slots.resize(device->limits.maxBindGroups);
    for (WGPUTextureViewImpl *v : used)
    {
        encoder->tracked.emplace_back(v);
        encoder->textures.emplace_back(v->texture.get());
    }

    VkCommandBuffer cmd = encoder->cmd;
    full_barrier(device->vk, cmd); // what came before (copies, other passes) is done with these textures
    VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
    ri.renderArea = {{0, 0}, {w, h}};
    ri.layerCount = 1;
    ri.colorAttachmentCount = static_cast<uint32_t>(colors.size());
    ri.pColorAttachments = colors.data();
    ri.pDepthAttachment = has_depth ? &depth : nullptr;
    ri.pStencilAttachment = has_stencil ? &stencil : nullptr;
    device->vk.vkCmdBeginRendering(cmd, &ri);
    // WebGPU's defaults for a new pass: the whole attachment, blend constant zero, stencil reference zero.
    set_viewport(device->vk, cmd, 0, 0, static_cast<float>(w), static_cast<float>(h), 0.0f, 1.0f);
    const VkRect2D all{{0, 0}, {w, h}};
    device->vk.vkCmdSetScissor(cmd, 0, 1, &all);
    const float zero[4] = {0, 0, 0, 0};
    device->vk.vkCmdSetBlendConstants(cmd, zero);
    device->vk.vkCmdSetStencilReference(cmd, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    return pass;
}

extern "C" void wgpuRenderPassEncoderSetPipeline(WGPURenderPassEncoder pass, WGPURenderPipeline pipeline)
{
    std::lock_guard guard(pass->encoder->device->lock);
    if (open(pass) == nullptr || pipeline == nullptr)
        return;
    pass->pipeline = Ref<WGPURenderPipelineImpl>(pipeline);
    pass->pipeline_changed = true;
    pass->encoder->tracked.emplace_back(pipeline);
}

extern "C" void wgpuRenderPassEncoderSetBindGroup(WGPURenderPassEncoder pass, uint32_t groupIndex, WGPUBindGroup group,
                                                  size_t dynamicOffsetCount, uint32_t const *dynamicOffsets)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr)
        return;
    if (groupIndex >= pass->bindings.slots.size() || group == nullptr || dynamicOffsetCount != group->layout->dynamic_count)
    {
        device->error(WGPUErrorType_Validation, "SetBindGroup: index beyond the limit, no group, or the wrong number of "
                                                "dynamic offsets");
        return;
    }
    auto &slot = pass->bindings.slots[groupIndex];
    slot.group = Ref<WGPUBindGroupImpl>(group);
    slot.offsets.assign(dynamicOffsets, dynamicOffsets + dynamicOffsetCount);
    slot.dirty = true;
    pass->encoder->tracked.emplace_back(group);
}

extern "C" void wgpuRenderPassEncoderSetImmediates(WGPURenderPassEncoder pass, uint32_t offset, void const *data, size_t size)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr)
        return;
    if (offset % 4 != 0 || size % 4 != 0 || offset + size > device->adapter->properties.limits.maxPushConstantsSize)
    {
        device->error(WGPUErrorType_Validation, "SetImmediates: offset and size must be multiples of 4, within the limit");
        return;
    }
    auto &bytes = pass->bindings.immediates;
    if (bytes.size() < offset + size)
        bytes.resize(offset + size, 0);
    std::memcpy(bytes.data() + offset, data, size);
    pass->bindings.immediates_dirty = true;
}

extern "C" void wgpuRenderPassEncoderSetVertexBuffer(WGPURenderPassEncoder pass, uint32_t slot, WGPUBuffer buffer,
                                                     uint64_t offset, uint64_t size)
{
    (void)size; // Vulkan reads to the end of the buffer; WebGPU's bound only matters for robustness checks
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr || buffer == nullptr)
        return;
    if (!(buffer->usage & WGPUBufferUsage_Vertex) || buffer->destroyed || offset > buffer->size || offset % 4 != 0)
    {
        device->error(WGPUErrorType_Validation, "SetVertexBuffer: no Vertex usage, destroyed, or a bad offset");
        return;
    }
    const VkDeviceSize o = offset;
    device->vk.vkCmdBindVertexBuffers(pass->encoder->cmd, slot, 1, &buffer->buffer, &o);
    pass->encoder->buffers.emplace_back(buffer);
}

extern "C" void wgpuRenderPassEncoderSetIndexBuffer(WGPURenderPassEncoder pass, WGPUBuffer buffer, WGPUIndexFormat format,
                                                    uint64_t offset, uint64_t size)
{
    (void)size;
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr || buffer == nullptr)
        return;
    const uint64_t index_bytes = format == WGPUIndexFormat_Uint32 ? 4 : 2;
    if (!(buffer->usage & WGPUBufferUsage_Index) || buffer->destroyed || offset > buffer->size ||
        offset % index_bytes != 0 || (format != WGPUIndexFormat_Uint16 && format != WGPUIndexFormat_Uint32))
    {
        device->error(WGPUErrorType_Validation, "SetIndexBuffer: no Index usage, destroyed, a bad format or offset");
        return;
    }
    device->vk.vkCmdBindIndexBuffer(pass->encoder->cmd, buffer->buffer, offset,
                                    format == WGPUIndexFormat_Uint32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    pass->has_index_buffer = true;
    pass->encoder->buffers.emplace_back(buffer);
}

extern "C" void wgpuRenderPassEncoderSetViewport(WGPURenderPassEncoder pass, float x, float y, float width, float height,
                                                 float minDepth, float maxDepth)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr)
        return;
    minDepth = near_unit(minDepth);
    maxDepth = near_unit(maxDepth);
    if (width < 0 || height < 0 || minDepth < 0 || maxDepth > 1 || minDepth > maxDepth)
    {
        char values[160];
        std::snprintf(values, sizeof(values), " (x %g, y %g, width %g, height %g, depth %g..%g)", x, y, width, height, minDepth,
                      maxDepth);
        device->error(WGPUErrorType_Validation, std::string("SetViewport: negative size, or depth outside 0..1") + values);
        return;
    }
    set_viewport(device->vk, pass->encoder->cmd, x, y, width, height, minDepth, maxDepth);
}

extern "C" void wgpuRenderPassEncoderSetScissorRect(WGPURenderPassEncoder pass, uint32_t x, uint32_t y, uint32_t width,
                                                    uint32_t height)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr)
        return;
    if (uint64_t{x} + width > pass->width || uint64_t{y} + height > pass->height)
    {
        device->error(WGPUErrorType_Validation, "SetScissorRect: outside the attachments");
        return;
    }
    const VkRect2D r{{static_cast<int32_t>(x), static_cast<int32_t>(y)}, {width, height}};
    device->vk.vkCmdSetScissor(pass->encoder->cmd, 0, 1, &r);
}

extern "C" void wgpuRenderPassEncoderSetBlendConstant(WGPURenderPassEncoder pass, WGPUColor const *color)
{
    std::lock_guard guard(pass->encoder->device->lock);
    if (WGPUDeviceImpl *device = open(pass))
    {
        const float c[4] = {static_cast<float>(color->r), static_cast<float>(color->g), static_cast<float>(color->b),
                            static_cast<float>(color->a)};
        device->vk.vkCmdSetBlendConstants(pass->encoder->cmd, c);
    }
}

extern "C" void wgpuRenderPassEncoderSetStencilReference(WGPURenderPassEncoder pass, uint32_t reference)
{
    std::lock_guard guard(pass->encoder->device->lock);
    if (WGPUDeviceImpl *device = open(pass))
        device->vk.vkCmdSetStencilReference(pass->encoder->cmd, VK_STENCIL_FACE_FRONT_AND_BACK, reference);
}

namespace
{
// Before a draw: the pipeline and whatever bindings changed. False (with an error) when the draw cannot go ahead.
bool ready(WGPUDeviceImpl *device, WGPURenderPassEncoderImpl *pass)
{
    if (!pass->pipeline)
    {
        device->error(WGPUErrorType_Validation, "a draw without a pipeline");
        return false;
    }
    VkCommandBuffer cmd = pass->encoder->cmd;
    if (pass->pipeline_changed)
        device->vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline->pipeline);
    if (!pass->bindings.flush(device, cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pass->pipeline.get(), pass->pipeline_changed))
        return false;
    pass->pipeline_changed = false;
    return true;
}
} // namespace

extern "C" void wgpuRenderPassEncoderDraw(WGPURenderPassEncoder pass, uint32_t vertexCount, uint32_t instanceCount,
                                          uint32_t firstVertex, uint32_t firstInstance)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr || !ready(device, pass))
        return;
    if (vertexCount > 0 && instanceCount > 0)
        device->vk.vkCmdDraw(pass->encoder->cmd, vertexCount, instanceCount, firstVertex, firstInstance);
}

extern "C" void wgpuRenderPassEncoderDrawIndexed(WGPURenderPassEncoder pass, uint32_t indexCount, uint32_t instanceCount,
                                                 uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr)
        return;
    if (!pass->has_index_buffer)
    {
        device->error(WGPUErrorType_Validation, "DrawIndexed without an index buffer");
        return;
    }
    if (!ready(device, pass))
        return;
    if (indexCount > 0 && instanceCount > 0)
        device->vk.vkCmdDrawIndexed(pass->encoder->cmd, indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
}

extern "C" void wgpuRenderPassEncoderEnd(WGPURenderPassEncoder pass)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (pass->ended)
        return;
    pass->ended = true;
    pass->encoder->in_pass = false;
    device->vk.vkCmdEndRendering(pass->encoder->cmd);
    full_barrier(device->vk, pass->encoder->cmd);
}

// Debug labels: names for GPU capture tools, which the console has none of. Accepted and dropped.
extern "C" void wgpuRenderPassEncoderInsertDebugMarker(WGPURenderPassEncoder, WGPUStringView)
{
}
extern "C" void wgpuRenderPassEncoderPushDebugGroup(WGPURenderPassEncoder, WGPUStringView)
{
}
extern "C" void wgpuRenderPassEncoderPopDebugGroup(WGPURenderPassEncoder)
{
}

extern "C" void wgpuRenderPassEncoderAddRef(WGPURenderPassEncoder pass)
{
    add_ref(pass);
}
extern "C" void wgpuRenderPassEncoderRelease(WGPURenderPassEncoder pass)
{
    release(pass);
}

extern "C" void wgpuQuerySetAddRef(WGPUQuerySet set)
{
    add_ref(set);
}
extern "C" void wgpuQuerySetRelease(WGPUQuerySet set)
{
    release(set);
}

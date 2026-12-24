/*
 * PS5MKWii WebGPU layer: bind group layouts, bind groups and pipeline layouts.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A bind group layout is a Vulkan descriptor set layout, and a bind group a descriptor set from the device's shared
 * pools; WebGPU's @group(n) @binding(m) are Vulkan's set n, binding m, as Tint writes them. A pipeline layout adds one
 * push-constant range at offset 0 for aurora's per-draw immediates (Spike 2 part B), visible to every stage.
 */
#include "internal.hpp"

#include <algorithm>

using namespace ps5wgpu;

// ---- descriptor pools ----
bool WGPUDeviceImpl::allocate_set(VkDescriptorSetLayout set_layout, VkDescriptorSet &set, VkDescriptorPool &from)
{
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &set_layout;
    if (!descriptor_pools.empty())
    {
        ai.descriptorPool = descriptor_pools.back();
        if (vk.vkAllocateDescriptorSets(device, &ai, &set) == VK_SUCCESS)
        {
            from = ai.descriptorPool;
            return true;
        }
        // Full (or fragmented): older pools take sets again as groups are freed; for now a new pool takes the load.
        for (VkDescriptorPool p : descriptor_pools)
        {
            ai.descriptorPool = p;
            if (vk.vkAllocateDescriptorSets(device, &ai, &set) == VK_SUCCESS)
            {
                from = p;
                return true;
            }
        }
    }
    // Sized for aurora: per frame, a few uniform groups with dynamic offsets and one texture group per draw.
    // The 4 samplers over 2048 are room the pool needs: RADV frees RADV_POOL_HEAP_OFFSET (32) bytes more to a pool's sets
    // than the memory it allocates, so a full pool's last set can lie past its end. Without them these sizes come to exactly
    // 10 pages of 16 KiB, with nothing mapped after, and the game crashed there as a race loaded its Mii spectators (console
    // runs 2026-12-24/01 and 02; scripts/descriptor_pool_check.sh). With them the last page has room to spare.
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1024},         {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1024},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1024},         {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 256},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 2048 + 4},            {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 2048},
    };
    VkDescriptorPoolCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    ci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT; // bind groups come and go one by one
    ci.maxSets = 2048;
    ci.poolSizeCount = static_cast<uint32_t>(std::size(sizes));
    ci.pPoolSizes = sizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    if (vk.vkCreateDescriptorPool(device, &ci, nullptr, &pool) != VK_SUCCESS)
        return false;
    descriptor_pools.push_back(pool);
    ai.descriptorPool = pool;
    if (vk.vkAllocateDescriptorSets(device, &ai, &set) != VK_SUCCESS)
        return false;
    from = pool;
    return true;
}

// ---- bind group layouts ----
namespace
{
VkShaderStageFlags vk_stages(WGPUShaderStage visibility)
{
    VkShaderStageFlags f = 0;
    if (visibility & WGPUShaderStage_Vertex)
        f |= VK_SHADER_STAGE_VERTEX_BIT;
    if (visibility & WGPUShaderStage_Fragment)
        f |= VK_SHADER_STAGE_FRAGMENT_BIT;
    if (visibility & WGPUShaderStage_Compute)
        f |= VK_SHADER_STAGE_COMPUTE_BIT;
    return f;
}

bool used(WGPUBufferBindingType t)
{
    return t != WGPUBufferBindingType_BindingNotUsed && t != WGPUBufferBindingType_Undefined;
}
bool used(WGPUSamplerBindingType t)
{
    return t != WGPUSamplerBindingType_BindingNotUsed && t != WGPUSamplerBindingType_Undefined;
}
bool used(WGPUTextureSampleType t)
{
    return t != WGPUTextureSampleType_BindingNotUsed && t != WGPUTextureSampleType_Undefined;
}
} // namespace

const WGPUBindGroupLayoutImpl::Binding *WGPUBindGroupLayoutImpl::find(uint32_t binding) const
{
    for (const Binding &b : bindings)
        if (b.binding == binding)
            return &b;
    return nullptr;
}

WGPUBindGroupLayoutImpl::~WGPUBindGroupLayoutImpl()
{
    WGPUDeviceImpl *d = device.get();
    std::lock_guard guard(d->lock);
    VkDescriptorSetLayout l = layout;
    d->bury(d->submitted, [d, l] { d->vk.vkDestroyDescriptorSetLayout(d->device, l, nullptr); });
}

extern "C" WGPUBindGroupLayout wgpuDeviceCreateBindGroupLayout(WGPUDevice device, WGPUBindGroupLayoutDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    auto *l = new WGPUBindGroupLayoutImpl;
    l->device = Ref<WGPUDeviceImpl>(device);
    std::vector<VkDescriptorSetLayoutBinding> vk_bindings;
    for (size_t i = 0; i < descriptor->entryCount; ++i)
    {
        const WGPUBindGroupLayoutEntry &e = descriptor->entries[i];
        WGPUBindGroupLayoutImpl::Binding b;
        b.binding = e.binding;
        const int kinds = used(e.buffer.type) + used(e.sampler.type) + used(e.texture.sampleType) +
                          (e.storageTexture.access != WGPUStorageTextureAccess_BindingNotUsed &&
                           e.storageTexture.access != WGPUStorageTextureAccess_Undefined);
        if (kinds != 1 || e.bindingArraySize > 1 || l->find(e.binding) != nullptr)
        {
            device->error(WGPUErrorType_Validation, "CreateBindGroupLayout: each entry needs exactly one buffer, sampler or "
                                                    "texture binding, a unique number, and no array (storage textures "
                                                    "are not supported)");
            release(l);
            return nullptr;
        }
        if (used(e.buffer.type))
        {
            b.dynamic = e.buffer.hasDynamicOffset != 0;
            const bool uniform = e.buffer.type == WGPUBufferBindingType_Uniform;
            b.type = uniform ? (b.dynamic ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER)
                             : (b.dynamic ? VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
        }
        else if (used(e.sampler.type))
            b.type = VK_DESCRIPTOR_TYPE_SAMPLER;
        else
            b.type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        l->bindings.push_back(b);
        VkDescriptorSetLayoutBinding vb{};
        vb.binding = e.binding;
        vb.descriptorType = b.type;
        vb.descriptorCount = 1;
        vb.stageFlags = vk_stages(e.visibility);
        vk_bindings.push_back(vb);
    }
    // Dynamic offsets come in binding-number order, in WebGPU and in Vulkan alike.
    std::sort(l->bindings.begin(), l->bindings.end(), [](const auto &a, const auto &b) { return a.binding < b.binding; });
    for (const auto &b : l->bindings)
        l->dynamic_count += b.dynamic ? 1 : 0;
    VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    ci.bindingCount = static_cast<uint32_t>(vk_bindings.size());
    ci.pBindings = vk_bindings.data();
    if (device->vk.vkCreateDescriptorSetLayout(device->device, &ci, nullptr, &l->layout) != VK_SUCCESS)
    {
        device->error(WGPUErrorType_OutOfMemory, "CreateBindGroupLayout: vkCreateDescriptorSetLayout failed");
        release(l);
        return nullptr;
    }
    return l;
}

extern "C" void wgpuBindGroupLayoutAddRef(WGPUBindGroupLayout layout)
{
    add_ref(layout);
}
extern "C" void wgpuBindGroupLayoutRelease(WGPUBindGroupLayout layout)
{
    release(layout);
}

// ---- bind groups ----
void WGPUBindGroupImpl::mark_used(uint64_t serial)
{
    last_use = serial;
    for (auto &b : buffers)
        b->last_use = serial;
    for (auto &v : views)
        v->texture->last_use = serial;
}

WGPUBindGroupImpl::~WGPUBindGroupImpl()
{
    WGPUDeviceImpl *d = layout->device.get();
    std::lock_guard guard(d->lock);
    if (set == VK_NULL_HANDLE)
        return;
    VkDescriptorSet s = set;
    VkDescriptorPool p = pool;
    d->bury(last_use, [d, s, p] { d->vk.vkFreeDescriptorSets(d->device, p, 1, &s); });
}

extern "C" WGPUBindGroup wgpuDeviceCreateBindGroup(WGPUDevice device, WGPUBindGroupDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    WGPUBindGroupLayoutImpl *layout = descriptor->layout;
    if (layout == nullptr || descriptor->entryCount != layout->bindings.size())
    {
        device->error(WGPUErrorType_Validation, "CreateBindGroup: no layout, or not one entry per layout binding");
        return nullptr;
    }
    auto *g = new WGPUBindGroupImpl;
    g->layout = Ref<WGPUBindGroupLayoutImpl>(layout);
    // Infos reserved up front: the writes point into them.
    std::vector<VkDescriptorBufferInfo> buffer_infos;
    std::vector<VkDescriptorImageInfo> image_infos;
    buffer_infos.reserve(descriptor->entryCount);
    image_infos.reserve(descriptor->entryCount);
    std::vector<VkWriteDescriptorSet> writes;
    const WGPULimits &limits = device->limits;
    for (size_t i = 0; i < descriptor->entryCount; ++i)
    {
        const WGPUBindGroupEntry &e = descriptor->entries[i];
        const WGPUBindGroupLayoutImpl::Binding *b = layout->find(e.binding);
        bool ok = b != nullptr;
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        if (ok)
        {
            w.dstBinding = b->binding;
            w.descriptorCount = 1;
            w.descriptorType = b->type;
        }
        if (ok && (b->type == VK_DESCRIPTOR_TYPE_SAMPLER))
        {
            ok = e.sampler != nullptr;
            if (ok)
            {
                g->samplers.emplace_back(e.sampler);
                image_infos.push_back({e.sampler->sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED});
                w.pImageInfo = &image_infos.back();
            }
        }
        else if (ok && b->type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE)
        {
            ok = e.textureView != nullptr && (e.textureView->texture->usage & WGPUTextureUsage_TextureBinding);
            if (ok)
            {
                g->views.emplace_back(e.textureView);
                image_infos.push_back({VK_NULL_HANDLE, e.textureView->view, VK_IMAGE_LAYOUT_GENERAL});
                w.pImageInfo = &image_infos.back();
            }
        }
        else if (ok)
        {
            WGPUBufferImpl *buf = e.buffer;
            const bool uniform =
                b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || b->type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            const uint64_t align = uniform ? limits.minUniformBufferOffsetAlignment : limits.minStorageBufferOffsetAlignment;
            ok = buf != nullptr && !buf->destroyed && e.offset <= buf->size &&
                 (buf->usage & (uniform ? WGPUBufferUsage_Uniform : WGPUBufferUsage_Storage)) && e.offset % align == 0;
            const uint64_t size = ok && e.size == WGPU_WHOLE_SIZE ? buf->size - e.offset : e.size;
            ok = ok && size > 0 && size <= buf->size - e.offset;
            if (ok)
            {
                g->buffers.emplace_back(buf);
                buffer_infos.push_back({buf->buffer, e.offset, size});
                w.pBufferInfo = &buffer_infos.back();
            }
        }
        if (!ok)
        {
            device->error(WGPUErrorType_Validation, "CreateBindGroup: entry " + std::to_string(e.binding) +
                                                        " does not match its layout (missing, wrong kind or usage, "
                                                        "or an offset or size outside the buffer)");
            release(g);
            return nullptr;
        }
        writes.push_back(w);
    }
    if (!device->allocate_set(layout->layout, g->set, g->pool))
    {
        device->error(WGPUErrorType_OutOfMemory, "CreateBindGroup: no descriptor set");
        release(g);
        return nullptr;
    }
    for (auto &w : writes)
        w.dstSet = g->set;
    device->vk.vkUpdateDescriptorSets(device->device, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return g;
}

extern "C" void wgpuBindGroupAddRef(WGPUBindGroup group)
{
    add_ref(group);
}
extern "C" void wgpuBindGroupRelease(WGPUBindGroup group)
{
    release(group);
}

// ---- pipeline layouts ----
WGPUPipelineLayoutImpl::~WGPUPipelineLayoutImpl()
{
    WGPUDeviceImpl *d = device.get();
    std::lock_guard guard(d->lock);
    VkPipelineLayout l = layout;
    d->bury(d->submitted, [d, l] { d->vk.vkDestroyPipelineLayout(d->device, l, nullptr); });
}

extern "C" WGPUPipelineLayout wgpuDeviceCreatePipelineLayout(WGPUDevice device, WGPUPipelineLayoutDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    const uint32_t push_max = device->adapter->properties.limits.maxPushConstantsSize;
    std::vector<VkDescriptorSetLayout> sets;
    for (size_t i = 0; i < descriptor->bindGroupLayoutCount; ++i)
    {
        if (descriptor->bindGroupLayouts[i] == nullptr)
        {
            device->error(WGPUErrorType_Validation, "CreatePipelineLayout: an empty bind group slot (not supported)");
            return nullptr;
        }
        sets.push_back(descriptor->bindGroupLayouts[i]->layout);
    }
    if (descriptor->bindGroupLayoutCount > device->limits.maxBindGroups || descriptor->immediateSize > push_max ||
        descriptor->immediateSize % 4 != 0)
    {
        device->error(WGPUErrorType_Validation, "CreatePipelineLayout: too many bind groups, or immediates beyond the "
                                                "limit or not a multiple of 4 bytes");
        return nullptr;
    }
    auto *l = new WGPUPipelineLayoutImpl;
    l->device = Ref<WGPUDeviceImpl>(device);
    for (size_t i = 0; i < descriptor->bindGroupLayoutCount; ++i)
        l->groups.emplace_back(descriptor->bindGroupLayouts[i]);
    l->immediate_size = descriptor->immediateSize;
    const VkPushConstantRange range{VK_SHADER_STAGE_ALL, 0, descriptor->immediateSize};
    VkPipelineLayoutCreateInfo ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    ci.setLayoutCount = static_cast<uint32_t>(sets.size());
    ci.pSetLayouts = sets.data();
    ci.pushConstantRangeCount = descriptor->immediateSize > 0 ? 1 : 0;
    ci.pPushConstantRanges = &range;
    if (device->vk.vkCreatePipelineLayout(device->device, &ci, nullptr, &l->layout) != VK_SUCCESS)
    {
        device->error(WGPUErrorType_OutOfMemory, "CreatePipelineLayout: vkCreatePipelineLayout failed");
        l->layout = VK_NULL_HANDLE;
        release(l);
        return nullptr;
    }
    return l;
}

extern "C" void wgpuPipelineLayoutAddRef(WGPUPipelineLayout layout)
{
    add_ref(layout);
}
extern "C" void wgpuPipelineLayoutRelease(WGPUPipelineLayout layout)
{
    release(layout);
}

// ---- binding in passes ----
bool PassBindings::flush(WGPUDeviceImpl *device, VkCommandBuffer cmd, VkPipelineBindPoint point, PipelineBase *pipeline,
                         bool pipeline_changed)
{
    WGPUPipelineLayoutImpl *layout = pipeline->layout.get();
    for (size_t i = 0; i < layout->groups.size(); ++i)
    {
        if (i >= slots.size() || !slots[i].group)
        {
            device->error(WGPUErrorType_Validation, "a draw or dispatch without bind group " + std::to_string(i) +
                                                        ", which its pipeline uses");
            return false;
        }
        if (slots[i].group->layout->layout != layout->groups[i]->layout)
        {
            // Vulkan accepts an identically defined layout; WebGPU, for layouts made separately, requires the same.
            const auto &a = slots[i].group->layout->bindings, &b = layout->groups[i]->bindings;
            const bool same = a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto &x, const auto &y) {
                                  return x.binding == y.binding && x.type == y.type;
                              });
            if (!same)
            {
                device->error(WGPUErrorType_Validation, "bind group " + std::to_string(i) +
                                                            " does not match its pipeline's layout");
                return false;
            }
        }
        if (pipeline_changed || slots[i].dirty)
        {
            device->vk.vkCmdBindDescriptorSets(cmd, point, layout->layout, static_cast<uint32_t>(i), 1,
                                               &slots[i].group->set, static_cast<uint32_t>(slots[i].offsets.size()),
                                               slots[i].offsets.data());
            slots[i].dirty = false;
        }
    }
    if (layout->immediate_size > 0 && (pipeline_changed || immediates_dirty))
    {
        std::vector<uint8_t> data(layout->immediate_size, 0);
        std::copy_n(immediates.begin(), std::min<size_t>(immediates.size(), data.size()), data.begin());
        device->vk.vkCmdPushConstants(cmd, layout->layout, VK_SHADER_STAGE_ALL, 0, layout->immediate_size, data.data());
        immediates_dirty = false;
    }
    return true;
}

/*
 * PS5MKWii WebGPU layer: shader modules. aurora gives WGSL; Tint (ps5/tint_compile.cpp, the path Spike 2 proved on the
 * console) turns each entry point into SPIR-V, and each becomes a Vulkan shader module.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every entry point is compiled when the module is made, as aurora's modules hold only the entry points it uses (a
 * vertex and a fragment shader, or one compute shader). WGSL errors are reported there, as Dawn reports them.
 */
#include "internal.hpp"

#include "tint_compile.hpp"

#include <cstring>
#include <mutex>

using namespace ps5wgpu;

const WGPUShaderModuleImpl::Entry *WGPUShaderModuleImpl::find(const char *name, size_t length, VkShaderStageFlagBits stage) const
{
    if (name == nullptr) // WebGPU: no name means the module's only entry point for this stage
    {
        const Entry *only = nullptr;
        for (const Entry &e : entries)
            if (e.stage == stage)
            {
                if (only != nullptr)
                    return nullptr;
                only = &e;
            }
        return only;
    }
    const size_t n = length == WGPU_STRLEN ? std::strlen(name) : length;
    for (const Entry &e : entries)
        if (e.stage == stage && e.name.size() == n && std::memcmp(e.name.data(), name, n) == 0)
            return &e;
    return nullptr;
}

WGPUShaderModuleImpl::~WGPUShaderModuleImpl()
{
    // Vulkan pipelines keep what they need: a shader module may go as soon as nothing will make a pipeline from it.
    std::lock_guard guard(device->lock);
    for (Entry &e : entries)
        device->vk.vkDestroyShaderModule(device->device, e.module, nullptr);
}

extern "C" WGPUShaderModule wgpuDeviceCreateShaderModule(WGPUDevice device, WGPUShaderModuleDescriptor const *descriptor)
{
    static std::once_flag tint_ready;
    std::call_once(tint_ready, [] { mkw::tint_compile::initialize(); });

    auto *m = new WGPUShaderModuleImpl;
    m->device = Ref<WGPUDeviceImpl>(device);
    const WGPUShaderSourceWGSL *wgsl = nullptr;
    for (const WGPUChainedStruct *c = descriptor->nextInChain; c != nullptr; c = c->next)
        if (c->sType == WGPUSType_ShaderSourceWGSL)
            wgsl = reinterpret_cast<const WGPUShaderSourceWGSL *>(c);
    if (wgsl == nullptr)
    {
        device->error(WGPUErrorType_Validation, "CreateShaderModule: only WGSL source is supported");
        return m;
    }

    // Tint runs outside the device lock: it is the slow part (milliseconds a shader), and touches no device state.
    const std::string source = to_string(wgsl->code);
    std::vector<mkw::tint_compile::EntryPoint> compiled;
    std::string error;
    if (!mkw::tint_compile::wgsl_to_spirv_all(source, compiled, error))
    {
        device->error(WGPUErrorType_Validation, "CreateShaderModule: " + error);
        return m;
    }

    std::lock_guard guard(device->lock);
    for (auto &ep : compiled)
    {
        WGPUShaderModuleImpl::Entry e;
        e.name = ep.name;
        e.stage = ep.stage == mkw::tint_compile::Stage::vertex     ? VK_SHADER_STAGE_VERTEX_BIT
                  : ep.stage == mkw::tint_compile::Stage::fragment ? VK_SHADER_STAGE_FRAGMENT_BIT
                                                                   : VK_SHADER_STAGE_COMPUTE_BIT;
        VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        ci.codeSize = ep.spirv.size() * sizeof(uint32_t);
        ci.pCode = ep.spirv.data();
        if (device->vk.vkCreateShaderModule(device->device, &ci, nullptr, &e.module) != VK_SUCCESS)
        {
            device->error(WGPUErrorType_OutOfMemory, "CreateShaderModule: vkCreateShaderModule failed for " + ep.name);
            return m; // the entries made so far are freed with the module
        }
        m->entries.push_back(std::move(e));
    }
    m->valid = true;
    return m;
}

extern "C" void wgpuShaderModuleAddRef(WGPUShaderModule module)
{
    add_ref(module);
}
extern "C" void wgpuShaderModuleRelease(WGPUShaderModule module)
{
    release(module);
}

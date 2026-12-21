/*
 * PS5MKWii WebGPU layer: render and compute pipelines, and compute passes.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Render pipelines use Vulkan 1.3's dynamic rendering (no VkRenderPass): the attachment formats go into the pipeline,
 * and render passes (pass.cpp, next) begin rendering straight onto texture views. Viewport, scissor, blend constant and
 * stencil reference are dynamic state, set by the pass as WebGPU sets them.
 */
#include "internal.hpp"

#include <algorithm>
#include <cstring>

using namespace ps5wgpu;

PipelineBase::~PipelineBase()
{
    WGPUDeviceImpl *d = layout->device.get();
    std::lock_guard guard(d->lock);
    if (pipeline == VK_NULL_HANDLE)
        return;
    VkPipeline p = pipeline;
    d->bury(last_use, [d, p] { d->vk.vkDestroyPipeline(d->device, p, nullptr); });
}

// ---- translations ----
namespace
{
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

VkStencilOp vk_stencil(WGPUStencilOperation o)
{
    switch (o)
    {
    case WGPUStencilOperation_Zero:
        return VK_STENCIL_OP_ZERO;
    case WGPUStencilOperation_Replace:
        return VK_STENCIL_OP_REPLACE;
    case WGPUStencilOperation_Invert:
        return VK_STENCIL_OP_INVERT;
    case WGPUStencilOperation_IncrementClamp:
        return VK_STENCIL_OP_INCREMENT_AND_CLAMP;
    case WGPUStencilOperation_DecrementClamp:
        return VK_STENCIL_OP_DECREMENT_AND_CLAMP;
    case WGPUStencilOperation_IncrementWrap:
        return VK_STENCIL_OP_INCREMENT_AND_WRAP;
    case WGPUStencilOperation_DecrementWrap:
        return VK_STENCIL_OP_DECREMENT_AND_WRAP;
    default:
        return VK_STENCIL_OP_KEEP;
    }
}

VkBlendFactor vk_blend(WGPUBlendFactor f, bool &dual)
{
    switch (f)
    {
    case WGPUBlendFactor_Zero:
        return VK_BLEND_FACTOR_ZERO;
    case WGPUBlendFactor_Src:
        return VK_BLEND_FACTOR_SRC_COLOR;
    case WGPUBlendFactor_OneMinusSrc:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case WGPUBlendFactor_SrcAlpha:
        return VK_BLEND_FACTOR_SRC_ALPHA;
    case WGPUBlendFactor_OneMinusSrcAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case WGPUBlendFactor_Dst:
        return VK_BLEND_FACTOR_DST_COLOR;
    case WGPUBlendFactor_OneMinusDst:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case WGPUBlendFactor_DstAlpha:
        return VK_BLEND_FACTOR_DST_ALPHA;
    case WGPUBlendFactor_OneMinusDstAlpha:
        return VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case WGPUBlendFactor_SrcAlphaSaturated:
        return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case WGPUBlendFactor_Constant:
        return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case WGPUBlendFactor_OneMinusConstant:
        return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    case WGPUBlendFactor_Src1:
        dual = true;
        return VK_BLEND_FACTOR_SRC1_COLOR;
    case WGPUBlendFactor_OneMinusSrc1:
        dual = true;
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
    case WGPUBlendFactor_Src1Alpha:
        dual = true;
        return VK_BLEND_FACTOR_SRC1_ALPHA;
    case WGPUBlendFactor_OneMinusSrc1Alpha:
        dual = true;
        return VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
    default:
        return VK_BLEND_FACTOR_ONE;
    }
}

VkBlendOp vk_blend_op(WGPUBlendOperation o)
{
    switch (o)
    {
    case WGPUBlendOperation_Subtract:
        return VK_BLEND_OP_SUBTRACT;
    case WGPUBlendOperation_ReverseSubtract:
        return VK_BLEND_OP_REVERSE_SUBTRACT;
    case WGPUBlendOperation_Min:
        return VK_BLEND_OP_MIN;
    case WGPUBlendOperation_Max:
        return VK_BLEND_OP_MAX;
    default:
        return VK_BLEND_OP_ADD;
    }
}

VkFormat vk_vertex_format(WGPUVertexFormat f)
{
    switch (f)
    {
    case WGPUVertexFormat_Uint8: return VK_FORMAT_R8_UINT;
    case WGPUVertexFormat_Uint8x2: return VK_FORMAT_R8G8_UINT;
    case WGPUVertexFormat_Uint8x4: return VK_FORMAT_R8G8B8A8_UINT;
    case WGPUVertexFormat_Sint8: return VK_FORMAT_R8_SINT;
    case WGPUVertexFormat_Sint8x2: return VK_FORMAT_R8G8_SINT;
    case WGPUVertexFormat_Sint8x4: return VK_FORMAT_R8G8B8A8_SINT;
    case WGPUVertexFormat_Unorm8: return VK_FORMAT_R8_UNORM;
    case WGPUVertexFormat_Unorm8x2: return VK_FORMAT_R8G8_UNORM;
    case WGPUVertexFormat_Unorm8x4: return VK_FORMAT_R8G8B8A8_UNORM;
    case WGPUVertexFormat_Snorm8: return VK_FORMAT_R8_SNORM;
    case WGPUVertexFormat_Snorm8x2: return VK_FORMAT_R8G8_SNORM;
    case WGPUVertexFormat_Snorm8x4: return VK_FORMAT_R8G8B8A8_SNORM;
    case WGPUVertexFormat_Uint16: return VK_FORMAT_R16_UINT;
    case WGPUVertexFormat_Uint16x2: return VK_FORMAT_R16G16_UINT;
    case WGPUVertexFormat_Uint16x4: return VK_FORMAT_R16G16B16A16_UINT;
    case WGPUVertexFormat_Sint16: return VK_FORMAT_R16_SINT;
    case WGPUVertexFormat_Sint16x2: return VK_FORMAT_R16G16_SINT;
    case WGPUVertexFormat_Sint16x4: return VK_FORMAT_R16G16B16A16_SINT;
    case WGPUVertexFormat_Unorm16: return VK_FORMAT_R16_UNORM;
    case WGPUVertexFormat_Unorm16x2: return VK_FORMAT_R16G16_UNORM;
    case WGPUVertexFormat_Unorm16x4: return VK_FORMAT_R16G16B16A16_UNORM;
    case WGPUVertexFormat_Snorm16: return VK_FORMAT_R16_SNORM;
    case WGPUVertexFormat_Snorm16x2: return VK_FORMAT_R16G16_SNORM;
    case WGPUVertexFormat_Snorm16x4: return VK_FORMAT_R16G16B16A16_SNORM;
    case WGPUVertexFormat_Float16: return VK_FORMAT_R16_SFLOAT;
    case WGPUVertexFormat_Float16x2: return VK_FORMAT_R16G16_SFLOAT;
    case WGPUVertexFormat_Float16x4: return VK_FORMAT_R16G16B16A16_SFLOAT;
    case WGPUVertexFormat_Float32: return VK_FORMAT_R32_SFLOAT;
    case WGPUVertexFormat_Float32x2: return VK_FORMAT_R32G32_SFLOAT;
    case WGPUVertexFormat_Float32x3: return VK_FORMAT_R32G32B32_SFLOAT;
    case WGPUVertexFormat_Float32x4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case WGPUVertexFormat_Uint32: return VK_FORMAT_R32_UINT;
    case WGPUVertexFormat_Uint32x2: return VK_FORMAT_R32G32_UINT;
    case WGPUVertexFormat_Uint32x3: return VK_FORMAT_R32G32B32_UINT;
    case WGPUVertexFormat_Uint32x4: return VK_FORMAT_R32G32B32A32_UINT;
    case WGPUVertexFormat_Sint32: return VK_FORMAT_R32_SINT;
    case WGPUVertexFormat_Sint32x2: return VK_FORMAT_R32G32_SINT;
    case WGPUVertexFormat_Sint32x3: return VK_FORMAT_R32G32B32_SINT;
    case WGPUVertexFormat_Sint32x4: return VK_FORMAT_R32G32B32A32_SINT;
    case WGPUVertexFormat_Unorm8x4BGRA: return VK_FORMAT_B8G8R8A8_UNORM;
    default: return VK_FORMAT_UNDEFINED;
    }
}

void vk_aspect_formats(VkFormat f, bool &depth, bool &stencil)
{
    depth = f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32 || f == VK_FORMAT_D24_UNORM_S8_UINT ||
            f == VK_FORMAT_D32_SFLOAT_S8_UINT || f == VK_FORMAT_D16_UNORM;
    stencil = f == VK_FORMAT_S8_UINT || f == VK_FORMAT_D24_UNORM_S8_UINT || f == VK_FORMAT_D32_SFLOAT_S8_UINT;
}

VkStencilOpState vk_stencil_face(const WGPUStencilFaceState &s, uint32_t read_mask, uint32_t write_mask)
{
    VkStencilOpState o{};
    o.failOp = vk_stencil(s.failOp);
    o.passOp = vk_stencil(s.passOp);
    o.depthFailOp = vk_stencil(s.depthFailOp);
    o.compareOp = s.compare == WGPUCompareFunction_Undefined ? VK_COMPARE_OP_ALWAYS : vk_compare(s.compare);
    o.compareMask = read_mask;
    o.writeMask = write_mask;
    return o; // the reference is dynamic state
}

const WGPUShaderModuleImpl::Entry *entry_of(WGPUShaderModuleImpl *module, WGPUStringView name, VkShaderStageFlagBits stage)
{
    if (module == nullptr || !module->valid)
        return nullptr;
    return module->find(name.data, name.length, stage);
}
} // namespace

// ---- render pipelines ----
extern "C" WGPURenderPipeline wgpuDeviceCreateRenderPipeline(WGPUDevice device, WGPURenderPipelineDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    const auto fail = [&](const std::string &why) -> WGPURenderPipeline {
        device->error(WGPUErrorType_Validation, "CreateRenderPipeline: " + why);
        return nullptr;
    };
    if (descriptor->layout == nullptr)
        return fail("an automatic layout (layout: null) is not supported");
    const VkPhysicalDeviceFeatures &has = device->adapter->features;
    std::vector<VkPipelineShaderStageCreateInfo> stages;
    const auto *vs = entry_of(descriptor->vertex.module, descriptor->vertex.entryPoint, VK_SHADER_STAGE_VERTEX_BIT);
    if (vs == nullptr)
        return fail("no such vertex entry point in a valid shader module");
    if (descriptor->vertex.constantCount > 0 || (descriptor->fragment && descriptor->fragment->constantCount > 0))
        return fail("pipeline-overridable constants are not supported");
    stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT,
                      vs->module, vs->name.c_str(), nullptr});
    if (descriptor->fragment != nullptr)
    {
        const auto *fs = entry_of(descriptor->fragment->module, descriptor->fragment->entryPoint, VK_SHADER_STAGE_FRAGMENT_BIT);
        if (fs == nullptr)
            return fail("no such fragment entry point in a valid shader module");
        stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
                          fs->module, fs->name.c_str(), nullptr});
    }

    // Vertex input. Unused buffer slots keep their numbers, as WebGPU slots are Vulkan bindings.
    std::vector<VkVertexInputBindingDescription> vbindings;
    std::vector<VkVertexInputAttributeDescription> vattrs;
    for (size_t i = 0; i < descriptor->vertex.bufferCount; ++i)
    {
        const WGPUVertexBufferLayout &b = descriptor->vertex.buffers[i];
        if (b.attributeCount == 0)
            continue;
        vbindings.push_back({static_cast<uint32_t>(i), static_cast<uint32_t>(b.arrayStride),
                             b.stepMode == WGPUVertexStepMode_Instance ? VK_VERTEX_INPUT_RATE_INSTANCE
                                                                       : VK_VERTEX_INPUT_RATE_VERTEX});
        for (size_t a = 0; a < b.attributeCount; ++a)
        {
            const VkFormat f = vk_vertex_format(b.attributes[a].format);
            if (f == VK_FORMAT_UNDEFINED)
                return fail("unknown vertex format");
            vattrs.push_back({b.attributes[a].shaderLocation, static_cast<uint32_t>(i), f,
                              static_cast<uint32_t>(b.attributes[a].offset)});
        }
    }
    VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vin.vertexBindingDescriptionCount = static_cast<uint32_t>(vbindings.size());
    vin.pVertexBindingDescriptions = vbindings.data();
    vin.vertexAttributeDescriptionCount = static_cast<uint32_t>(vattrs.size());
    vin.pVertexAttributeDescriptions = vattrs.data();

    const WGPUPrimitiveState &prim = descriptor->primitive;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    switch (prim.topology)
    {
    case WGPUPrimitiveTopology_PointList:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
        break;
    case WGPUPrimitiveTopology_LineList:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
        break;
    case WGPUPrimitiveTopology_LineStrip:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
        break;
    case WGPUPrimitiveTopology_TriangleStrip:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
        break;
    default:
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        break;
    }
    // WebGPU always restarts strips at the all-ones index; Vulkan does so when asked, for strips.
    ia.primitiveRestartEnable = (ia.topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP ||
                                 ia.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP) ? VK_TRUE : VK_FALSE;

    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1;
    vp.scissorCount = 1;

    const WGPUDepthStencilState *ds = descriptor->depthStencil;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = VK_POLYGON_MODE_FILL;
    rs.cullMode = prim.cullMode == WGPUCullMode_Front  ? VK_CULL_MODE_FRONT_BIT
                  : prim.cullMode == WGPUCullMode_Back ? VK_CULL_MODE_BACK_BIT
                                                       : VK_CULL_MODE_NONE;
    rs.frontFace = prim.frontFace == WGPUFrontFace_CW ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rs.lineWidth = 1.0f;
    if (prim.unclippedDepth)
    {
        if (!has.depthClamp)
            return fail("unclippedDepth needs depth clamping, which this GPU lacks");
        rs.depthClampEnable = VK_TRUE;
    }
    if (ds != nullptr && (ds->depthBias != 0 || ds->depthBiasSlopeScale != 0.0f || ds->depthBiasClamp != 0.0f))
    {
        if (ds->depthBiasClamp != 0.0f && !has.depthBiasClamp)
            return fail("depthBiasClamp needs a GPU feature this one lacks");
        rs.depthBiasEnable = VK_TRUE;
        rs.depthBiasConstantFactor = static_cast<float>(ds->depthBias);
        rs.depthBiasSlopeFactor = ds->depthBiasSlopeScale;
        rs.depthBiasClamp = ds->depthBiasClamp;
    }

    const uint32_t samples = std::max(1u, descriptor->multisample.count);
    const VkSampleMask sample_mask = descriptor->multisample.mask;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = static_cast<VkSampleCountFlagBits>(samples);
    ms.pSampleMask = &sample_mask;
    ms.alphaToCoverageEnable = descriptor->multisample.alphaToCoverageEnabled ? VK_TRUE : VK_FALSE;

    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    if (ds != nullptr)
    {
        const VkFormat f = vk_format(device, ds->format);
        bool has_depth = false, has_stencil = false;
        vk_aspect_formats(f, has_depth, has_stencil);
        if (!has_depth && !has_stencil)
            return fail("the depth-stencil format is not a depth or stencil format this device has");
        if (has_depth)
            rendering.depthAttachmentFormat = f;
        if (has_stencil)
            rendering.stencilAttachmentFormat = f;
        dss.depthTestEnable = has_depth ? VK_TRUE : VK_FALSE;
        dss.depthWriteEnable = has_depth && ds->depthWriteEnabled == WGPUOptionalBool_True ? VK_TRUE : VK_FALSE;
        dss.depthCompareOp = ds->depthCompare == WGPUCompareFunction_Undefined ? VK_COMPARE_OP_ALWAYS : vk_compare(ds->depthCompare);
        dss.stencilTestEnable = has_stencil ? VK_TRUE : VK_FALSE;
        dss.front = vk_stencil_face(ds->stencilFront, ds->stencilReadMask, ds->stencilWriteMask);
        dss.back = vk_stencil_face(ds->stencilBack, ds->stencilReadMask, ds->stencilWriteMask);
        dss.minDepthBounds = 0.0f;
        dss.maxDepthBounds = 1.0f;
    }

    std::vector<VkPipelineColorBlendAttachmentState> blends;
    std::vector<VkFormat> color_formats;
    bool dual = false;
    if (descriptor->fragment != nullptr)
        for (size_t i = 0; i < descriptor->fragment->targetCount; ++i)
        {
            const WGPUColorTargetState &t = descriptor->fragment->targets[i];
            VkPipelineColorBlendAttachmentState b{};
            if (t.format == WGPUTextureFormat_Undefined) // a gap: no attachment at this location
            {
                color_formats.push_back(VK_FORMAT_UNDEFINED);
                blends.push_back(b);
                continue;
            }
            const VkFormat f = vk_format(device, t.format);
            if (f == VK_FORMAT_UNDEFINED)
                return fail("unsupported colour target format");
            color_formats.push_back(f);
            if (t.blend != nullptr)
            {
                b.blendEnable = VK_TRUE;
                b.srcColorBlendFactor = vk_blend(t.blend->color.srcFactor, dual);
                b.dstColorBlendFactor = t.blend->color.dstFactor == WGPUBlendFactor_Undefined
                                            ? VK_BLEND_FACTOR_ZERO
                                            : vk_blend(t.blend->color.dstFactor, dual);
                b.colorBlendOp = vk_blend_op(t.blend->color.operation);
                b.srcAlphaBlendFactor = vk_blend(t.blend->alpha.srcFactor, dual);
                b.dstAlphaBlendFactor = t.blend->alpha.dstFactor == WGPUBlendFactor_Undefined
                                            ? VK_BLEND_FACTOR_ZERO
                                            : vk_blend(t.blend->alpha.dstFactor, dual);
                b.alphaBlendOp = vk_blend_op(t.blend->alpha.operation);
                // WebGPU's Min and Max ignore the factors; Vulkan does too, but the layer validates them as One.
                if (b.colorBlendOp == VK_BLEND_OP_MIN || b.colorBlendOp == VK_BLEND_OP_MAX)
                    b.srcColorBlendFactor = b.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
                if (b.alphaBlendOp == VK_BLEND_OP_MIN || b.alphaBlendOp == VK_BLEND_OP_MAX)
                    b.srcAlphaBlendFactor = b.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            }
            b.colorWriteMask = static_cast<VkColorComponentFlags>(t.writeMask & 0xF); // R, G, B, A: the same bits
            blends.push_back(b);
        }
    if (dual && std::find(device->features.begin(), device->features.end(), WGPUFeatureName_DualSourceBlending) ==
                    device->features.end())
        return fail("dual-source blend factors need the DualSourceBlending feature");
    if (blends.size() > 1 && !has.independentBlend)
        for (const auto &b : blends)
            if (std::memcmp(&b, &blends[0], sizeof(b)) != 0)
                return fail("different blending per target needs a GPU feature this one lacks");
    rendering.colorAttachmentCount = static_cast<uint32_t>(color_formats.size());
    rendering.pColorAttachmentFormats = color_formats.data();
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = static_cast<uint32_t>(blends.size());
    cb.pAttachments = blends.data();

    const VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                                      VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = static_cast<uint32_t>(std::size(dynamic));
    dyn.pDynamicStates = dynamic;

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext = &rendering;
    ci.stageCount = static_cast<uint32_t>(stages.size());
    ci.pStages = stages.data();
    ci.pVertexInputState = &vin;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vp;
    ci.pRasterizationState = &rs;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = ds != nullptr ? &dss : nullptr;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &dyn;
    ci.layout = descriptor->layout->layout;

    auto *p = new WGPURenderPipelineImpl;
    p->layout = Ref<WGPUPipelineLayoutImpl>(descriptor->layout);
    const auto started = Clock::now();
    const VkResult made = device->vk.vkCreateGraphicsPipelines(device->device, VK_NULL_HANDLE, 1, &ci, nullptr, &p->pipeline);
    count_pipeline(started);
    if (made != VK_SUCCESS)
    {
        p->pipeline = VK_NULL_HANDLE;
        release(p);
        device->error(WGPUErrorType_Internal, "CreateRenderPipeline: vkCreateGraphicsPipelines failed");
        return nullptr;
    }
    return p;
}

extern "C" void wgpuRenderPipelineAddRef(WGPURenderPipeline pipeline)
{
    add_ref(pipeline);
}
extern "C" void wgpuRenderPipelineRelease(WGPURenderPipeline pipeline)
{
    release(pipeline);
}

// ---- compute pipelines ----
extern "C" WGPUComputePipeline wgpuDeviceCreateComputePipeline(WGPUDevice device, WGPUComputePipelineDescriptor const *descriptor)
{
    std::lock_guard guard(device->lock);
    const auto *cs = entry_of(descriptor->compute.module, descriptor->compute.entryPoint, VK_SHADER_STAGE_COMPUTE_BIT);
    if (descriptor->layout == nullptr || cs == nullptr || descriptor->compute.constantCount > 0)
    {
        device->error(WGPUErrorType_Validation, "CreateComputePipeline: needs an explicit layout and a compute entry point "
                                                "of a valid module (no overridable constants)");
        return nullptr;
    }
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                cs->module, cs->name.c_str(), nullptr};
    ci.layout = descriptor->layout->layout;
    auto *p = new WGPUComputePipelineImpl;
    p->layout = Ref<WGPUPipelineLayoutImpl>(descriptor->layout);
    const auto started = Clock::now();
    const VkResult made = device->vk.vkCreateComputePipelines(device->device, VK_NULL_HANDLE, 1, &ci, nullptr, &p->pipeline);
    count_pipeline(started);
    if (made != VK_SUCCESS)
    {
        p->pipeline = VK_NULL_HANDLE;
        release(p);
        device->error(WGPUErrorType_Internal, "CreateComputePipeline: vkCreateComputePipelines failed");
        return nullptr;
    }
    return p;
}

extern "C" void wgpuComputePipelineAddRef(WGPUComputePipeline pipeline)
{
    add_ref(pipeline);
}
extern "C" void wgpuComputePipelineRelease(WGPUComputePipeline pipeline)
{
    release(pipeline);
}

// ---- compute passes ----
extern "C" WGPUComputePassEncoder wgpuCommandEncoderBeginComputePass(WGPUCommandEncoder encoder,
                                                                    WGPUComputePassDescriptor const *descriptor)
{
    (void)descriptor;
    WGPUDeviceImpl *device = encoder->device.get();
    std::lock_guard guard(device->lock);
    auto *pass = new WGPUComputePassEncoderImpl;
    pass->encoder = Ref<WGPUCommandEncoderImpl>(encoder);
    if (encoder->finished || encoder->in_pass)
    {
        device->error(WGPUErrorType_Validation, "BeginComputePass: the encoder is finished or has a pass open");
        pass->ended = true; // an invalid pass: its commands are dropped
        return pass;
    }
    encoder->in_pass = true;
    pass->bindings.slots.resize(device->limits.maxBindGroups);
    return pass;
}

namespace
{
// A pass's commands go to its encoder only while the pass is open.
WGPUDeviceImpl *open(WGPUComputePassEncoderImpl *pass)
{
    return pass->ended ? nullptr : pass->encoder->device.get();
}
} // namespace

extern "C" void wgpuComputePassEncoderSetPipeline(WGPUComputePassEncoder pass, WGPUComputePipeline pipeline)
{
    std::lock_guard guard(pass->encoder->device->lock);
    if (open(pass) == nullptr || pipeline == nullptr)
        return;
    pass->pipeline = Ref<WGPUComputePipelineImpl>(pipeline);
    pass->pipeline_changed = true;
    pass->encoder->tracked.emplace_back(pipeline);
}

extern "C" void wgpuComputePassEncoderSetBindGroup(WGPUComputePassEncoder pass, uint32_t groupIndex, WGPUBindGroup group,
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

extern "C" void wgpuComputePassEncoderDispatchWorkgroups(WGPUComputePassEncoder pass, uint32_t x, uint32_t y, uint32_t z)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (open(pass) == nullptr)
        return;
    if (!pass->pipeline)
    {
        device->error(WGPUErrorType_Validation, "DispatchWorkgroups without a pipeline");
        return;
    }
    VkCommandBuffer cmd = pass->encoder->cmd;
    if (pass->pipeline_changed)
        device->vk.vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pass->pipeline->pipeline);
    if (!pass->bindings.flush(device, cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pass->pipeline.get(), pass->pipeline_changed))
        return;
    pass->pipeline_changed = false;
    // WebGPU orders each dispatch after the last, as it does every use of a resource: the conservative barrier.
    full_barrier(device->vk, cmd);
    if (x > 0 && y > 0 && z > 0)
        device->vk.vkCmdDispatch(cmd, x, y, z);
}

extern "C" void wgpuComputePassEncoderEnd(WGPUComputePassEncoder pass)
{
    WGPUDeviceImpl *device = pass->encoder->device.get();
    std::lock_guard guard(device->lock);
    if (pass->ended)
        return;
    pass->ended = true;
    pass->encoder->in_pass = false;
    full_barrier(device->vk, pass->encoder->cmd);
}

extern "C" void wgpuComputePassEncoderAddRef(WGPUComputePassEncoder pass)
{
    add_ref(pass);
}
extern "C" void wgpuComputePassEncoderRelease(WGPUComputePassEncoder pass)
{
    release(pass);
}

// Not called by aurora (its immediates are per draw), but the same as the render pass's: the bytes are kept and pushed
// before the next dispatch.
extern "C" void wgpuComputePassEncoderSetImmediates(WGPUComputePassEncoder pass, uint32_t offset, void const *data, size_t size)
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

/*
 * PS5MKWii: check Spike 2 part B's pipelines on the build machine before the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Builds one graphics pipeline from each aurora GX shader in aurora_shaders.h, the same way spikes/vulkan does
 * (no vertex input, layouts from Tint's report, 64-byte push constants, one render pass per colour-target count),
 * on Mesa's software Vulkan driver with the Khronos validation layer on. Exit 0 only if every pipeline is built and
 * the layer reports no error or warning.
 */

#include <vulkan/vulkan.h>

#include "aurora_shaders.h"

#include <cstdio>
#include <cstring>

namespace
{
unsigned layer_messages = 0;

VKAPI_ATTR VkBool32 VKAPI_CALL on_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                          VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT *data,
                                          void *)
{
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    {
        ++layer_messages;
        std::printf("  validation: %s\n", data->pMessage);
    }
    return VK_FALSE;
}

#define CHECK(call)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        VkResult r_ = (call);                                                                                          \
        if (r_ != VK_SUCCESS)                                                                                          \
        {                                                                                                              \
            std::printf("FAIL %s: VkResult %d\n", #call, static_cast<int>(r_));                                        \
            return 1;                                                                                                  \
        }                                                                                                              \
    } while (0)
} // namespace

int main()
{
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_1;
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    const char *extensions[] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkDebugUtilsMessengerCreateInfoEXT messenger{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
    messenger.pfnUserCallback = on_message;
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.pNext = &messenger;
    ii.pApplicationInfo = &app;
    ii.enabledLayerCount = 1;
    ii.ppEnabledLayerNames = layers;
    ii.enabledExtensionCount = 1;
    ii.ppEnabledExtensionNames = extensions;
    VkInstance instance = VK_NULL_HANDLE;
    CHECK(vkCreateInstance(&ii, nullptr, &instance));
    // The pNext messenger above only covers instance creation; this one sees every later call.
    auto create_messenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
    VkDebugUtilsMessengerEXT watcher = VK_NULL_HANDLE;
    if (create_messenger == nullptr || create_messenger(instance, &messenger, nullptr, &watcher) != VK_SUCCESS)
    {
        std::printf("FAIL no debug messenger: validation results would be blind\n");
        return 1;
    }

    uint32_t count = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(instance, &count, &gpu);
    if (count == 0)
    {
        std::printf("FAIL no Vulkan device\n");
        return 1;
    }
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu, &props);
    std::printf("device: %s\n", props.deviceName);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &priority;
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    VkDevice device = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(gpu, &di, nullptr, &device));

    unsigned built = 0;
    for (uint32_t s = 0; s < aurora_shader_count; ++s)
    {
        const AuroraShader &sh = aurora_shaders[s];
        const unsigned before = layer_messages;
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
        mi.codeSize = sh.vert_bytes;
        mi.pCode = sh.vert;
        CHECK(vkCreateShaderModule(device, &mi, nullptr, &vm));
        mi.codeSize = sh.frag_bytes;
        mi.pCode = sh.frag;
        CHECK(vkCreateShaderModule(device, &mi, nullptr, &fm));

        uint32_t max_set = 0;
        for (uint32_t i = 0; i < sh.binding_count; ++i)
            max_set = sh.bindings[i].set > max_set ? sh.bindings[i].set : max_set;
        VkDescriptorSetLayout sets[4] = {};
        for (uint32_t set = 0; set <= max_set && set < 4; ++set)
        {
            VkDescriptorSetLayoutBinding e[8]{};
            uint32_t n = 0;
            for (uint32_t i = 0; i < sh.binding_count && n < 8; ++i)
                if (sh.bindings[i].set == set)
                    e[n++] = {sh.bindings[i].binding, sh.bindings[i].type, 1, sh.bindings[i].stages, nullptr};
            VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            li.bindingCount = n;
            li.pBindings = e;
            CHECK(vkCreateDescriptorSetLayout(device, &li, nullptr, &sets[set]));
        }
        VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sh.push_constant_bytes};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = max_set + 1;
        pli.pSetLayouts = sets;
        pli.pushConstantRangeCount = sh.push_constant_bytes ? 1 : 0;
        pli.pPushConstantRanges = &push;
        VkPipelineLayout layout = VK_NULL_HANDLE;
        CHECK(vkCreatePipelineLayout(device, &pli, nullptr, &layout));

        VkAttachmentDescription atts[2]{};
        VkAttachmentReference refs[2]{};
        for (uint32_t a = 0; a < sh.color_outputs && a < 2; ++a)
        {
            atts[a].format = a == 0 ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
            atts[a].samples = VK_SAMPLE_COUNT_1_BIT;
            atts[a].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            atts[a].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            atts[a].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            atts[a].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            atts[a].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            atts[a].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            refs[a] = {a, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = sh.color_outputs;
        sub.pColorAttachments = refs;
        VkRenderPassCreateInfo rpi{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rpi.attachmentCount = sh.color_outputs;
        rpi.pAttachments = atts;
        rpi.subpassCount = 1;
        rpi.pSubpasses = &sub;
        VkRenderPass pass = VK_NULL_HANDLE;
        CHECK(vkCreateRenderPass(device, &rpi, nullptr, &pass));

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, sh.vert_entry, nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, sh.frag_entry, nullptr};
        VkPipelineVertexInputStateCreateInfo vin{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState ba[2]{};
        ba[0].colorWriteMask = ba[1].colorWriteMask = 0xF;
        VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        cb.attachmentCount = sh.color_outputs;
        cb.pAttachments = ba;
        const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        ds.dynamicStateCount = 2;
        ds.pDynamicStates = dyn;
        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
        pi.stageCount = 2;
        pi.pStages = stages;
        pi.pVertexInputState = &vin;
        pi.pInputAssemblyState = &ia;
        pi.pViewportState = &vp;
        pi.pRasterizationState = &rs;
        pi.pMultisampleState = &ms;
        pi.pColorBlendState = &cb;
        pi.pDynamicState = &ds;
        pi.layout = layout;
        pi.renderPass = pass;
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pi, nullptr, &pipeline);
        const bool clean = layer_messages == before;
        std::printf("%s %s: pipeline %s, validation %s\n", r == VK_SUCCESS && clean ? "PASS" : "FAIL", sh.name,
                    r == VK_SUCCESS ? "built" : "failed", clean ? "clean" : "reported problems");
        if (r == VK_SUCCESS && clean)
            ++built;
    }
    std::printf("%u of %u aurora pipelines built cleanly\n", built, aurora_shader_count);
    return built == aurora_shader_count ? 0 : 1;
}

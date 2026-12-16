/*
 * PS5MKWii Spike 2: Vulkan directly on the PS5's GPU (mihawk-99's RADV), no Dawn.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Draws a spinning, colour-changing triangle on a dark blue screen through VK_KHR_display (VideoOut), at the
 * display's own rate, the way aurora's frames will reach the screen. Setup follows PS5_Vulkan's smoke test
 * (radv/radv_smoke.c, Mihawk-99, GPL-3.0-or-later): no loader, every command from RADV's
 * vk_icdGetInstanceProcAddr.
 *
 * PASS on the console = the triangle turns smoothly. Every step and, every 10 s, the frame rate go to klog and to
 * /app0/spike-vulkan.txt (fetch it over FTP).
 *
 * Part B (when built after scripts/aurora_shaders.sh): before the triangle, build one graphics pipeline from each real
 * aurora GX shader (aurora's own WGSL, compiled by Tint to SPIR-V on the build machine), with the resource layout Tint
 * reports, and log how long the driver took to compile each. These are the shaders every Mario Kart Wii draw uses.
 *
 * Part C (when built with the `tint` marker): compile the same aurora WGSL on the console with Tint built for the
 * PS5, as aurora will while the game runs, time it, and check the SPIR-V is word for word the build machine's.
 */

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <unistd.h>
#include <string>
#include <vector>

#include "shaders.h" // shader_triangle_vert, shader_triangle_frag (SPIR-V, from shaders/)
#if __has_include("aurora_shaders.h")
#include "aurora_shaders.h" // part B: real aurora GX shaders as SPIR-V (scripts/aurora_shaders.sh, not committed)
#define SPIKE_PART_B 1
#endif
#if SPIKE_TINT && SPIKE_PART_B
#include "tint_compile.hpp" // part C: Tint compiled for the PS5 (scripts/setup_tint.sh ps5)
#endif

extern "C"
{
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);
int sceKernelDebugOutText(int channel, const char *text);
int ps5_klog_capture_stderr(const char *prefix);
int sceSystemServiceHideSplashScreen(void);
}

namespace
{
FILE *results = nullptr;

void report(const char *fmt, ...)
{
    char line[400];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    char klog[440];
    std::snprintf(klog, sizeof(klog), "[PS5MKWii spike-vulkan] %s\n", line);
    sceKernelDebugOutText(0, klog);
    if (results != nullptr)
    {
        std::fprintf(results, "%s\n", line);
        std::fflush(results);
    }
}

[[noreturn]] void stop(const char *what, VkResult result)
{
    report("FAIL %s (VkResult %d)", what, static_cast<int>(result));
    for (;;) // returning from main crashes this launch context
        sleep(1);
}

#define VK_FUNCS(X)                                                                                                    \
    X(CreateInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties)                                        \
    X(GetPhysicalDeviceQueueFamilyProperties) X(CreateDevice) X(GetDeviceProcAddr)                                      \
    X(GetPhysicalDeviceDisplayPropertiesKHR) X(GetDisplayModePropertiesKHR) X(CreateDisplayPlaneSurfaceKHR)             \
    X(GetPhysicalDeviceSurfaceCapabilitiesKHR) X(GetPhysicalDeviceSurfaceFormatsKHR)                                    \
    X(GetPhysicalDeviceSurfaceSupportKHR)
#define DEV_FUNCS(X)                                                                                                   \
    X(GetDeviceQueue) X(CreateSwapchainKHR) X(GetSwapchainImagesKHR) X(AcquireNextImageKHR) X(QueuePresentKHR)          \
    X(CreateImageView) X(CreateRenderPass) X(CreateFramebuffer) X(CreateShaderModule) X(CreatePipelineLayout)           \
    X(CreateGraphicsPipelines) X(CreateCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer)                     \
    X(EndCommandBuffer) X(ResetCommandBuffer) X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindPipeline)              \
    X(CmdDraw) X(CmdPushConstants) X(CmdSetViewport) X(CmdSetScissor) X(QueueSubmit) X(CreateSemaphore)                 \
    X(CreateFence) X(WaitForFences) X(ResetFences) X(CreateDescriptorSetLayout) X(DestroyPipeline)
#define DECLARE(name) PFN_vk##name vk##name = nullptr;
VK_FUNCS(DECLARE)
DEV_FUNCS(DECLARE)

double seconds()
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<double>(ts.tv_sec) + ts.tv_nsec * 1e-9;
}

VkShaderModule module(VkDevice device, const uint32_t *code, size_t bytes)
{
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule m = VK_NULL_HANDLE;
    const VkResult r = vkCreateShaderModule(device, &info, nullptr, &m);
    if (r != VK_SUCCESS)
        stop("vkCreateShaderModule", r);
    return m;
}
} // namespace

int main()
{
    const int captured = ps5_klog_capture_stderr("[PS5MKWii spike-vulkan:stderr] ");
    results = std::fopen("/app0/spike-vulkan.txt", "w");
    report("spike 2 starts; driver messages to klog: %s", captured == 0 ? "yes" : "no");

    vkCreateInstance = reinterpret_cast<PFN_vkCreateInstance>(vk_icdGetInstanceProcAddr(nullptr, "vkCreateInstance"));
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "PS5MKWii spike 2";
    app.apiVersion = VK_API_VERSION_1_3;
    const char *instance_ext[] = {VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_DISPLAY_EXTENSION_NAME};
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pApplicationInfo = &app;
    instance_info.enabledExtensionCount = 2;
    instance_info.ppEnabledExtensionNames = instance_ext;
    VkInstance instance = VK_NULL_HANDLE;
    VkResult r = vkCreateInstance(&instance_info, nullptr, &instance);
    if (r != VK_SUCCESS)
        stop("vkCreateInstance", r);
#define LOAD_I(name) vk##name = reinterpret_cast<PFN_vk##name>(vk_icdGetInstanceProcAddr(instance, "vk" #name));
    VK_FUNCS(LOAD_I)

    uint32_t count = 1;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    vkEnumeratePhysicalDevices(instance, &count, &gpu);
    if (count == 0)
        stop("no physical device", VK_ERROR_INITIALIZATION_FAILED);
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(gpu, &props);
    report("PASS device %s, Vulkan %u.%u", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
           VK_API_VERSION_MINOR(props.apiVersion));

    VkQueueFamilyProperties families[8];
    count = 8;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
    uint32_t family = UINT32_MAX;
    for (uint32_t i = 0; i < count && family == UINT32_MAX; ++i)
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
            family = i;
    if (family == UINT32_MAX)
        stop("no graphics queue", VK_ERROR_INITIALIZATION_FAILED);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const char *device_ext[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = device_ext;
    VkDevice device = VK_NULL_HANDLE;
    r = vkCreateDevice(gpu, &device_info, nullptr, &device);
    if (r != VK_SUCCESS)
        stop("vkCreateDevice", r);
#define LOAD_D(name) vk##name = reinterpret_cast<PFN_vk##name>(vkGetDeviceProcAddr(device, "vk" #name));
    DEV_FUNCS(LOAD_D)
    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, family, 0, &queue);
    report("PASS device and queue");

    // The display (VideoOut) and a swapchain on it
    VkDisplayPropertiesKHR display{};
    count = 1;
    vkGetPhysicalDeviceDisplayPropertiesKHR(gpu, &count, &display);
    VkDisplayModePropertiesKHR modes[4];
    uint32_t mode_count = 4;
    if (count == 0 || vkGetDisplayModePropertiesKHR(gpu, display.display, &mode_count, modes) < VK_SUCCESS ||
        mode_count == 0)
        stop("no display or display mode", VK_ERROR_INITIALIZATION_FAILED);
    report("PASS display %ux%u, %u mode(s), first at %.3f Hz", display.physicalResolution.width,
           display.physicalResolution.height, mode_count, modes[0].parameters.refreshRate / 1000.0);
    VkDisplaySurfaceCreateInfoKHR surface_info{VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR};
    surface_info.displayMode = modes[0].displayMode;
    surface_info.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    surface_info.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
    surface_info.imageExtent = modes[0].parameters.visibleRegion;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    r = vkCreateDisplayPlaneSurfaceKHR(instance, &surface_info, nullptr, &surface);
    if (r != VK_SUCCESS)
        stop("vkCreateDisplayPlaneSurfaceKHR", r);
    VkBool32 supported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(gpu, family, surface, &supported);
    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps);
    VkSurfaceFormatKHR formats[16];
    count = 16;
    vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &count, formats);
    if (!supported || count == 0)
        stop("surface not presentable", VK_ERROR_SURFACE_LOST_KHR);
    const VkSurfaceFormatKHR format = formats[0];
    const VkExtent2D extent = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : surface_info.imageExtent;

    VkSwapchainCreateInfoKHR swap_info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    swap_info.surface = surface;
    swap_info.minImageCount = caps.minImageCount < 2 ? 2 : caps.minImageCount;
    swap_info.imageFormat = format.format;
    swap_info.imageColorSpace = format.colorSpace;
    swap_info.imageExtent = extent;
    swap_info.imageArrayLayers = 1;
    swap_info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    swap_info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    swap_info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    swap_info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    swap_info.clipped = VK_TRUE;
    VkSwapchainKHR swapchain = VK_NULL_HANDLE;
    r = vkCreateSwapchainKHR(device, &swap_info, nullptr, &swapchain);
    if (r != VK_SUCCESS)
        stop("vkCreateSwapchainKHR", r);
    count = 0;
    vkGetSwapchainImagesKHR(device, swapchain, &count, nullptr);
    std::vector<VkImage> images(count);
    vkGetSwapchainImagesKHR(device, swapchain, &count, images.data());
    report("PASS swapchain %ux%u, %u images, format %d, FIFO", extent.width, extent.height, count,
           static_cast<int>(format.format));

    // Render pass, framebuffers, pipeline
    VkAttachmentDescription color{};
    color.format = format.format;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color_ref;
    VkSubpassDependency dep{};
    dep.srcSubpass = VK_SUBPASS_EXTERNAL;
    dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    VkRenderPassCreateInfo rp_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp_info.attachmentCount = 1;
    rp_info.pAttachments = &color;
    rp_info.subpassCount = 1;
    rp_info.pSubpasses = &subpass;
    rp_info.dependencyCount = 1;
    rp_info.pDependencies = &dep;
    VkRenderPass render_pass = VK_NULL_HANDLE;
    if ((r = vkCreateRenderPass(device, &rp_info, nullptr, &render_pass)) != VK_SUCCESS)
        stop("vkCreateRenderPass", r);

    std::vector<VkImageView> views(images.size());
    std::vector<VkFramebuffer> framebuffers(images.size());
    for (size_t i = 0; i < images.size(); ++i)
    {
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = images[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = format.format;
        view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if ((r = vkCreateImageView(device, &view_info, nullptr, &views[i])) != VK_SUCCESS)
            stop("vkCreateImageView", r);
        VkFramebufferCreateInfo fb_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb_info.renderPass = render_pass;
        fb_info.attachmentCount = 1;
        fb_info.pAttachments = &views[i];
        fb_info.width = extent.width;
        fb_info.height = extent.height;
        fb_info.layers = 1;
        if ((r = vkCreateFramebuffer(device, &fb_info, nullptr, &framebuffers[i])) != VK_SUCCESS)
            stop("vkCreateFramebuffer", r);
    }

    const double t_compile = seconds();
    VkShaderModule vert = module(device, shader_triangle_vert, sizeof(shader_triangle_vert));
    VkShaderModule frag = module(device, shader_triangle_frag, sizeof(shader_triangle_frag));
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(float) * 2};
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &push;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(device, &layout_info, nullptr, &layout);
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert,
                 "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag,
                 "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vertex_input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    const VkDynamicState dynamic_states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    VkGraphicsPipelineCreateInfo pipe_info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipe_info.stageCount = 2;
    pipe_info.pStages = stages;
    pipe_info.pVertexInputState = &vertex_input;
    pipe_info.pInputAssemblyState = &assembly;
    pipe_info.pViewportState = &viewport;
    pipe_info.pRasterizationState = &raster;
    pipe_info.pMultisampleState = &multisample;
    pipe_info.pColorBlendState = &blend;
    pipe_info.pDynamicState = &dynamic;
    pipe_info.layout = layout;
    pipe_info.renderPass = render_pass;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if ((r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pipe_info, nullptr, &pipeline)) != VK_SUCCESS)
        stop("vkCreateGraphicsPipelines", r);
    report("PASS pipeline built in %.1f ms (shader compile on the console)", (seconds() - t_compile) * 1000.0);

#if SPIKE_PART_B
    // Part B: a pipeline from each aurora GX shader. aurora pulls vertices from a storage buffer itself, so there is
    // no vertex input state; its 64-byte per-draw "immediates" are Vulkan push constants after Tint.
    unsigned b_pass = 0;
    for (uint32_t s = 0; s < aurora_shader_count; ++s)
    {
        const AuroraShader &sh = aurora_shaders[s];
        const double t0 = seconds();
        VkShaderModule av = module(device, sh.vert, sh.vert_bytes);
        VkShaderModule af = module(device, sh.frag, sh.frag_bytes);
        uint32_t max_set = 0;
        for (uint32_t i = 0; i < sh.binding_count; ++i)
            max_set = sh.bindings[i].set > max_set ? sh.bindings[i].set : max_set;
        VkDescriptorSetLayout set_layouts[4] = {};
        for (uint32_t set = 0; set <= max_set && set < 4; ++set)
        {
            VkDescriptorSetLayoutBinding entries[8]{};
            uint32_t n = 0;
            for (uint32_t i = 0; i < sh.binding_count && n < 8; ++i)
                if (sh.bindings[i].set == set)
                    entries[n++] = {sh.bindings[i].binding, sh.bindings[i].type, 1, sh.bindings[i].stages, nullptr};
            VkDescriptorSetLayoutCreateInfo dsl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
            dsl.bindingCount = n;
            dsl.pBindings = entries;
            if ((r = vkCreateDescriptorSetLayout(device, &dsl, nullptr, &set_layouts[set])) != VK_SUCCESS)
                stop("part B vkCreateDescriptorSetLayout", r);
        }
        VkPushConstantRange apush{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sh.push_constant_bytes};
        VkPipelineLayoutCreateInfo apl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        apl.setLayoutCount = max_set + 1;
        apl.pSetLayouts = set_layouts;
        apl.pushConstantRangeCount = sh.push_constant_bytes ? 1 : 0;
        apl.pPushConstantRanges = &apush;
        VkPipelineLayout alayout = VK_NULL_HANDLE;
        if ((r = vkCreatePipelineLayout(device, &apl, nullptr, &alayout)) != VK_SUCCESS)
            stop("part B vkCreatePipelineLayout", r);

        // A render pass with as many colour targets as the shader writes (aurora's normal target is the second)
        VkAttachmentDescription atts[2]{};
        VkAttachmentReference refs[2]{};
        for (uint32_t a = 0; a < sh.color_outputs && a < 2; ++a)
        {
            atts[a] = color;
            atts[a].format = a == 0 ? format.format : VK_FORMAT_R8G8B8A8_UNORM;
            atts[a].finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            refs[a] = {a, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        VkSubpassDescription asub{};
        asub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        asub.colorAttachmentCount = sh.color_outputs;
        asub.pColorAttachments = refs;
        VkRenderPassCreateInfo arp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        arp.attachmentCount = sh.color_outputs;
        arp.pAttachments = atts;
        arp.subpassCount = 1;
        arp.pSubpasses = &asub;
        VkRenderPass apass = VK_NULL_HANDLE;
        if ((r = vkCreateRenderPass(device, &arp, nullptr, &apass)) != VK_SUCCESS)
            stop("part B vkCreateRenderPass", r);

        VkPipelineShaderStageCreateInfo astages[2]{};
        astages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, av,
                      sh.vert_entry, nullptr};
        astages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, af,
                      sh.frag_entry, nullptr};
        VkPipelineColorBlendAttachmentState ablend[2] = {blend_attachment, blend_attachment};
        VkPipelineColorBlendStateCreateInfo ab = blend;
        ab.attachmentCount = sh.color_outputs;
        ab.pAttachments = ablend;
        VkGraphicsPipelineCreateInfo api = pipe_info;
        api.pStages = astages;
        api.pColorBlendState = &ab;
        api.layout = alayout;
        api.renderPass = apass;
        VkPipeline apipe = VK_NULL_HANDLE;
        r = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &api, nullptr, &apipe);
        const double ms = (seconds() - t0) * 1000.0;
        if (r == VK_SUCCESS)
        {
            ++b_pass;
            report("PASS part B %s: pipeline in %.1f ms (%u bindings, %u colour targets)", sh.name, ms,
                   sh.binding_count, sh.color_outputs);
            vkDestroyPipeline(device, apipe, nullptr);
        }
        else
            report("FAIL part B %s: vkCreateGraphicsPipelines VkResult %d", sh.name, static_cast<int>(r));
    }
    report("%s part B: %u of %u aurora shaders built", b_pass == aurora_shader_count ? "PASS" : "FAIL", b_pass,
           aurora_shader_count);
#else
    report("part B not built in (run scripts/aurora_shaders.sh before building)");
#endif

#if SPIKE_TINT && SPIKE_PART_B
    // Part C: aurora's WGSL compiled on the console by Tint, compared with the build machine's SPIR-V
    {
        const double ti = seconds();
        mkw::tint_compile::initialize();
        report("part C: Tint initialised in %.1f ms", (seconds() - ti) * 1000.0);
        unsigned c_same = 0;
        for (uint32_t s = 0; s < aurora_shader_count; ++s)
        {
            const AuroraShader &sh = aurora_shaders[s];
            const struct
            {
                const char *entry;
                const uint32_t *expected;
                size_t bytes;
            } eps[2] = {{sh.vert_entry, sh.vert, sh.vert_bytes}, {sh.frag_entry, sh.frag, sh.frag_bytes}};
            bool same = true;
            double ms = 0;
            for (const auto &ep : eps)
            {
                std::vector<uint32_t> words;
                std::string error;
                const double t0 = seconds();
                const bool ok = mkw::tint_compile::wgsl_to_spirv(sh.wgsl, ep.entry, words, error);
                ms += (seconds() - t0) * 1000.0;
                if (!ok)
                {
                    report("FAIL part C %s %s: %s", sh.name, ep.entry, error.c_str());
                    same = false;
                    continue;
                }
                same = same && words.size() * 4 == ep.bytes && std::memcmp(words.data(), ep.expected, ep.bytes) == 0;
            }
            c_same += same;
            report("%s part C %s: compiled on the console in %.1f ms, %s", same ? "PASS" : "FAIL", sh.name, ms,
                   same ? "identical to the build machine" : "DIFFERENT from the build machine");
        }
        report("%s part C: %u of %u aurora shaders compiled on the console and identical", c_same == aurora_shader_count ? "PASS" : "FAIL",
               c_same, aurora_shader_count);
    }
#endif

    // Frame loop
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    VkCommandPool pool = VK_NULL_HANDLE;
    vkCreateCommandPool(device, &pool_info, nullptr, &pool);
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    alloc.commandPool = pool;
    alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(device, &alloc, &cmd);
    VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore acquired = VK_NULL_HANDLE, rendered = VK_NULL_HANDLE;
    vkCreateSemaphore(device, &sem_info, nullptr, &acquired);
    vkCreateSemaphore(device, &sem_info, nullptr, &rendered);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(device, &fence_info, nullptr, &fence);

    const double start = seconds();
    double window_start = start;
    unsigned frames = 0, window_frames = 0;
    for (;;)
    {
        uint32_t index = 0;
        r = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX, acquired, VK_NULL_HANDLE, &index);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            stop("vkAcquireNextImageKHR", r);
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &begin);
        VkClearValue clear{};
        clear.color = {{0.02f, 0.05f, 0.16f, 1.0f}};
        VkRenderPassBeginInfo rp_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rp_begin.renderPass = render_pass;
        rp_begin.framebuffer = framebuffers[index];
        rp_begin.renderArea = {{0, 0}, extent};
        rp_begin.clearValueCount = 1;
        rp_begin.pClearValues = &clear;
        vkCmdBeginRenderPass(cmd, &rp_begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        const VkViewport vp{0, 0, static_cast<float>(extent.width), static_cast<float>(extent.height), 0, 1};
        const VkRect2D scissor{{0, 0}, extent};
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
        const float t = static_cast<float>(seconds() - start);
        const float pc[2] = {t, static_cast<float>(extent.width) / static_cast<float>(extent.height)};
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(pc), pc);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        vkEndCommandBuffer(cmd);

        const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.waitSemaphoreCount = 1;
        submit.pWaitSemaphores = &acquired;
        submit.pWaitDstStageMask = &wait_stage;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        submit.signalSemaphoreCount = 1;
        submit.pSignalSemaphores = &rendered;
        vkResetFences(device, 1, &fence);
        if ((r = vkQueueSubmit(queue, 1, &submit, fence)) != VK_SUCCESS)
            stop("vkQueueSubmit", r);
        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
        present.waitSemaphoreCount = 1;
        present.pWaitSemaphores = &rendered;
        present.swapchainCount = 1;
        present.pSwapchains = &swapchain;
        present.pImageIndices = &index;
        r = vkQueuePresentKHR(queue, &present);
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
            stop("vkQueuePresentKHR", r);
        vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX);

        ++frames;
        ++window_frames;
        if (frames == 1)
        {
            report("PASS first frame presented");
            // The system's splash screen covers the app until the app hides it (the first console run, 16 Dec, drew
            // 18603 frames behind it). Hidden once the first frame is up, so the triangle replaces it directly.
            const int hidden = sceSystemServiceHideSplashScreen();
            report("%s splash screen hidden (result %d)", hidden == 0 ? "PASS" : "FAIL", hidden);
        }
        const double now = seconds();
        if (now - window_start >= 10.0)
        {
            report("frames %u, last 10 s at %.2f fps", frames, window_frames / (now - window_start));
            window_start = now;
            window_frames = 0;
        }
    }
}

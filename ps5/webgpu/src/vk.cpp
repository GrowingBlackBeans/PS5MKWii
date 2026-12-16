/*
 * PS5MKWii WebGPU layer: Vulkan entry points.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The PS5 has no Vulkan loader: RADV is linked into the app and answers vk_icdGetInstanceProcAddr (as Spike 2 does).
 * The build machine uses the loader's vkGetInstanceProcAddr, so the same layer runs there on Mesa's software Vulkan with
 * Khronos's validation layer.
 */
#include "internal.hpp"

extern "C"
{
#if defined(__PROSPERO__)
    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance instance, const char *name);
#else
    VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vkGetInstanceProcAddr(VkInstance instance, const char *name);
#endif
}

namespace ps5wgpu
{
PFN_vkGetInstanceProcAddr vk_entry()
{
#if defined(__PROSPERO__)
    return vk_icdGetInstanceProcAddr;
#else
    return vkGetInstanceProcAddr;
#endif
}

bool load_global(Vk &vk)
{
    const auto get = vk_entry();
#define PS5WGPU_VK_LOAD(name) vk.name = reinterpret_cast<PFN_##name>(get(VK_NULL_HANDLE, #name));
    PS5WGPU_VK_GLOBAL(PS5WGPU_VK_LOAD)
#undef PS5WGPU_VK_LOAD
    return vk.vkCreateInstance != nullptr && vk.vkEnumerateInstanceExtensionProperties != nullptr;
}

void load_instance(Vk &vk, VkInstance instance)
{
    const auto get = vk_entry();
#define PS5WGPU_VK_LOAD(name) vk.name = reinterpret_cast<PFN_##name>(get(instance, #name));
    PS5WGPU_VK_INSTANCE(PS5WGPU_VK_LOAD)
#undef PS5WGPU_VK_LOAD
}

void load_device(Vk &vk, VkDevice device)
{
#define PS5WGPU_VK_LOAD(name) vk.name = reinterpret_cast<PFN_##name>(vk.vkGetDeviceProcAddr(device, #name));
    PS5WGPU_VK_DEVICE(PS5WGPU_VK_LOAD)
#undef PS5WGPU_VK_LOAD
}

std::string to_string(WGPUStringView view)
{
    if (view.data == nullptr)
        return {};
    if (view.length == WGPU_STRLEN)
        return std::string(view.data);
    return std::string(view.data, view.length);
}

WGPUStringView view_of(const std::string &text)
{
    return WGPUStringView{text.c_str(), text.size()};
}

WGPUStringView view_of(const char *text)
{
    return WGPUStringView{text, WGPU_STRLEN};
}

void full_barrier(const Vk &vk, VkCommandBuffer cmd)
{
#if defined(PS5WGPU_TEST_NO_BARRIERS)
    // Only in the deliberately broken build scripts/webgpu_layer_check.sh makes, to prove synchronization validation
    // would catch a missing barrier.
    (void)vk, (void)cmd;
    return;
#endif
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier,
                            0, nullptr, 0, nullptr);
}

void host_barrier(const Vk &vk, VkCommandBuffer cmd)
{
    VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    host.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vk.vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, nullptr,
                            0, nullptr);
}
} // namespace ps5wgpu

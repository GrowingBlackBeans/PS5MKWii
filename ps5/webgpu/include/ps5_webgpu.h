/*
 * PS5MKWii WebGPU layer: the layer's own additions to the WebGPU C API.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Surface sources: chain one (a bare WGPUChainedStruct with this sType) into WGPUSurfaceDescriptor. The values sit far
 * from Dawn's own sTypes. ps5/patches/wiicompiled/0005 names the display one in aurora with the same number.
 */
#pragma once

#include <webgpu/webgpu.h>

// The console's display, through VK_KHR_display (VideoOut), as Spike 2 shows frames.
#define PS5WGPU_STYPE_SURFACE_SOURCE_DISPLAY ((WGPUSType)0x50530001)
// No screen at all (VK_EXT_headless_surface): presentation tested on the build machine.
#define PS5WGPU_STYPE_SURFACE_SOURCE_HEADLESS ((WGPUSType)0x50530002)

#ifdef __cplusplus
extern "C" {
#endif
// The mode a display surface shows its frames in: its largest, and the fastest of those. Asked of Vulkan with a short-lived
// instance, so it answers before aurora has made one (the SDL shim's window size). False when there is no display.
bool ps5wgpu_display_mode(uint32_t *width, uint32_t *height, uint32_t *refresh_millihertz);

// What making shaders and pipelines has cost since the program started: shows whether a launch used the saved ones.
typedef struct PS5WGPUCompileStats
{
    uint32_t shaders_translated; // WGSL modules Tint turned into SPIR-V
    uint32_t shaders_loaded;     // modules whose SPIR-V came from the application's cache instead
    double shader_ms;            // both together
    uint32_t pipelines;
    double pipeline_ms;
    double slowest_pipeline_ms;
} PS5WGPUCompileStats;
void ps5wgpu_compile_stats(PS5WGPUCompileStats *stats);
#ifdef __cplusplus
}
#endif

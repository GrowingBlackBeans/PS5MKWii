/*
 * PS5MKWii WebGPU layer: surfaces. For now the object and its reference counting; creating it on VK_KHR_display, and
 * configure, acquire and present, come with the presentation part (ps5/webgpu/map.tsv, area "present").
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "internal.hpp"

using namespace ps5wgpu;

extern "C" void wgpuSurfaceAddRef(WGPUSurface surface)
{
    add_ref(surface);
}
extern "C" void wgpuSurfaceRelease(WGPUSurface surface)
{
    release(surface);
}

/*
 * PS5MKWii: reads back what the product presents (scripts/frame_loop_check.sh), on the build machine only.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Bound with --wrap=wgpuSurfacePresent: every 30th frame, before it is presented, the frame's centre and corner pixels are
 * copied out and printed as "PIXELS <present number> <centre> <top left> <bottom right>", each RRGGBB.
 * And --wrap=aurora_initialize: aurora passes over software GPUs unless allowed, and the build machine has no other.
 * And --wrap=ps5wgpu_display_mode: the base PS5's display mode, which the build machine has no display to give.
 * From the first frame on, a crash prints its call stack (the game is over by then, so the runtime needs no faults itself).
 */
#include "internal.hpp"

#include <aurora/aurora.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <execinfo.h>
#include <unistd.h>

extern "C" WGPUStatus __real_wgpuSurfacePresent(WGPUSurface surface);
extern "C" AuroraInfo __real_aurora_initialize(int argc, char *argv[], const AuroraConfig *config);

extern "C" bool __wrap_ps5wgpu_display_mode(uint32_t *width, uint32_t *height, uint32_t *refresh_millihertz)
{
    *width = 3840, *height = 2160, *refresh_millihertz = 59940;
    return true;
}

extern "C" AuroraInfo __wrap_aurora_initialize(int argc, char *argv[], const AuroraConfig *config)
{
    AuroraConfig allowed = *config;
    allowed.allowCpuAdapter = true;
    return __real_aurora_initialize(argc, argv, &allowed);
}

namespace
{
uint32_t pixel(WGPUSurface surface, uint32_t x, uint32_t y)
{
    WGPUDevice device = surface->device.get();
    WGPUBufferDescriptor bd{};
    bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    bd.size = 256;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(device, &bd);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);
    WGPUTexelCopyTextureInfo from{};
    from.texture = surface->frame.get();
    from.origin = {x, y, 0};
    from.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferInfo to{};
    to.buffer = buffer;
    to.layout.bytesPerRow = 256;
    to.layout.rowsPerImage = 1;
    const WGPUExtent3D size{1, 1, 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder, &from, &to, &size);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    WGPUQueue queue = wgpuDeviceGetQueue(device);
    wgpuQueueSubmit(queue, 1, &commands);
    WGPUBufferMapCallbackInfo info{};
    info.mode = WGPUCallbackMode_WaitAnyOnly;
    info.callback = [](WGPUMapAsyncStatus, WGPUStringView, void *, void *) {};
    WGPUFutureWaitInfo wait{wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, 256, info), false};
    wgpuInstanceWaitAny(surface->instance.get(), 1, &wait, UINT64_MAX);
    uint8_t bytes[4]{};
    if (const void *mapped = wgpuBufferGetConstMappedRange(buffer, 0, 4))
        std::memcpy(bytes, mapped, 4);
    wgpuBufferUnmap(buffer);
    wgpuQueueRelease(queue);
    wgpuCommandBufferRelease(commands);
    wgpuCommandEncoderRelease(encoder);
    wgpuBufferRelease(buffer);
    const bool bgra = surface->config.format == WGPUTextureFormat_BGRA8Unorm;
    return uint32_t{bytes[bgra ? 2 : 0]} << 16 | uint32_t{bytes[1]} << 8 | bytes[bgra ? 0 : 2];
}

void print_stack(int number, siginfo_t *, void *)
{
    void *frames[48];
    backtrace_symbols_fd(frames, backtrace(frames, 48), STDERR_FILENO);
    std::signal(number, SIG_DFL);
    raise(number);
}

void watch_for_crashes()
{
    void *warm_up[1];
    backtrace(warm_up, 1); // loads what backtrace needs outside the handler
    struct sigaction action{};
    action.sa_sigaction = print_stack;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    for (int number : {SIGSEGV, SIGBUS, SIGABRT})
        sigaction(number, &action, nullptr);
}
} // namespace

extern "C" WGPUStatus __wrap_wgpuSurfacePresent(WGPUSurface surface)
{
    static unsigned presents = 0;
    if (presents == 0)
        watch_for_crashes();
    if (++presents % 30 == 0)
    {
        const uint32_t w = surface->config.width, h = surface->config.height;
        std::fprintf(stderr, "PIXELS %u %06x %06x %06x (%ux%u)\n", presents, pixel(surface, w / 2, h / 2), pixel(surface, 0, 0),
                     pixel(surface, w - 1, h - 1), w, h);
    }
    return __real_wgpuSurfacePresent(surface);
}

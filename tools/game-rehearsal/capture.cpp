/*
 * PS5MKWii: runs the real game on the build machine without a display (scripts/game_rehearsal.sh).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * --wrap=wgpuSurfacePresent: counts frames, and saves every MKW_CAPTURE_EVERYth one as $MKW_CAPTURE_DIR/frame-<n>.bmp.
 *   They are pictures of the game: the script keeps them out of the repo.
 * --wrap=aurora_initialize: allows a software GPU, the only one here.
 * --wrap=ps5wgpu_display_mode: a small display (1280x720), because software rendering is slow;
 *   MKW_CAPTURE_4K=1 asks for the console's 3840x2160.
 * --wrap=wgpuDeviceCreateTexture: logs each texture that comes from a texture pack, with its size and mip levels.
 */
#include "guest_abi/guest_region.h"
#include "internal.hpp"
#include "memory.h"

#include <aurora/aurora.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

extern "C" WGPUStatus __real_wgpuSurfacePresent(WGPUSurface surface);
extern "C" WGPUTexture __real_wgpuDeviceCreateTexture(WGPUDevice device, const WGPUTextureDescriptor *descriptor);
extern "C" AuroraInfo __real_aurora_initialize(int argc, char *argv[], const AuroraConfig *config);

extern "C" bool __wrap_ps5wgpu_display_mode(uint32_t *width, uint32_t *height, uint32_t *refresh_millihertz)
{
    static const bool tv = std::getenv("MKW_CAPTURE_4K") != nullptr; // the console's own mode
    *width = tv ? 3840 : 1280, *height = tv ? 2160 : 720, *refresh_millihertz = 59940;
    return true;
}

extern "C" WGPUTexture __wrap_wgpuDeviceCreateTexture(WGPUDevice device, const WGPUTextureDescriptor *descriptor)
{
    const WGPUStringView label = descriptor->label;
    const std::string name = label.data == nullptr ? "" : label.length == WGPU_STRLEN ? label.data : std::string(label.data, label.length);
    if (name.starts_with("TextureReplacement "))
        std::fprintf(stderr, "[texture] %s %ux%u, %u levels\n", name.c_str() + 19, descriptor->size.width, descriptor->size.height,
                     descriptor->mipLevelCount);
    return __real_wgpuDeviceCreateTexture(device, descriptor);
}

extern "C" AuroraInfo __wrap_aurora_initialize(int argc, char *argv[], const AuroraConfig *config)
{
    AuroraConfig allowed = *config;
    allowed.allowCpuAdapter = true;
    return __real_aurora_initialize(argc, argv, &allowed);
}

namespace
{
// Which of the game's screens is up ("section": 0x21 is a 2-player race) and how many players here are in the race, read from the
// game's memory: the only sign of either on a driver that draws nothing. "-" until the game has made them.
std::string where()
{
    try
    {
        const uint32_t manager = Memory::Read32(MKW_GADDR(809C1E38)), data = Memory::Read32(MKW_GADDR(809BD728));
        const uint32_t section = manager != 0 ? Memory::Read32(manager) : 0;
        if (section == 0 || data == 0)
            return "-";
        char text[64];
        std::snprintf(text, sizeof(text), "section 0x%02x, local players %u", static_cast<unsigned>(Memory::Read32(section)),
                      static_cast<unsigned>(Memory::Read8(data + 0x20 + 6)));
        return text;
    }
    catch (...)
    {
        return "-";
    }
}

void save(WGPUSurface surface, const std::string &path)
{
    const uint32_t w = surface->config.width, h = surface->config.height, pitch = (w * 4 + 255) & ~255u;
    WGPUDevice device = surface->device.get();
    WGPUBufferDescriptor bd{};
    bd.usage = WGPUBufferUsage_CopyDst | WGPUBufferUsage_MapRead;
    bd.size = uint64_t{pitch} * h;
    WGPUBuffer buffer = wgpuDeviceCreateBuffer(device, &bd);
    WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(device, nullptr);
    WGPUTexelCopyTextureInfo from{};
    from.texture = surface->frame.get();
    from.aspect = WGPUTextureAspect_All;
    WGPUTexelCopyBufferInfo to{};
    to.buffer = buffer;
    to.layout.bytesPerRow = pitch;
    to.layout.rowsPerImage = h;
    const WGPUExtent3D size{w, h, 1};
    wgpuCommandEncoderCopyTextureToBuffer(encoder, &from, &to, &size);
    WGPUCommandBuffer commands = wgpuCommandEncoderFinish(encoder, nullptr);
    WGPUQueue queue = wgpuDeviceGetQueue(device);
    wgpuQueueSubmit(queue, 1, &commands);
    WGPUBufferMapCallbackInfo info{};
    info.mode = WGPUCallbackMode_WaitAnyOnly;
    info.callback = [](WGPUMapAsyncStatus, WGPUStringView, void *, void *) {};
    WGPUFutureWaitInfo wait{wgpuBufferMapAsync(buffer, WGPUMapMode_Read, 0, bd.size, info), false};
    wgpuInstanceWaitAny(surface->instance.get(), 1, &wait, UINT64_MAX);
    if (const auto *mapped = static_cast<const uint8_t *>(wgpuBufferGetConstMappedRange(buffer, 0, bd.size)))
    {
        const bool bgra = surface->config.format == WGPUTextureFormat_BGRA8Unorm;
        std::vector<uint8_t> out(54 + size_t{w} * h * 3);
        const auto le32 = [&](size_t at, uint32_t v) { std::memcpy(&out[at], &v, 4); };
        out[0] = 'B', out[1] = 'M', out[26] = 1, out[28] = 24;
        le32(2, uint32_t(out.size())), le32(10, 54), le32(14, 40), le32(18, w), le32(22, h);
        // BMP rows go bottom up; w * 3 is a multiple of 4 at 1280
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x)
            {
                const uint8_t *p = mapped + size_t{y} * pitch + x * 4;
                uint8_t *q = &out[54 + (size_t{h - 1 - y} * w + x) * 3];
                q[0] = p[bgra ? 0 : 2], q[1] = p[1], q[2] = p[bgra ? 2 : 0];
            }
        if (std::FILE *f = std::fopen(path.c_str(), "wb"))
            std::fwrite(out.data(), 1, out.size(), f), std::fclose(f);
    }
    wgpuBufferUnmap(buffer);
    wgpuQueueRelease(queue);
    wgpuCommandBufferRelease(commands);
    wgpuCommandEncoderRelease(encoder);
    wgpuBufferRelease(buffer);
}
} // namespace

extern "C" WGPUStatus __wrap_wgpuSurfacePresent(WGPUSurface surface)
{
    static unsigned presents = 0;
    static const auto start = std::chrono::steady_clock::now();
    static const char *dir = std::getenv("MKW_CAPTURE_DIR"), *every_text = std::getenv("MKW_CAPTURE_EVERY");
    static const unsigned every = every_text ? unsigned(std::atoi(every_text)) : 60;
    if (++presents == 1 || (every && presents % every == 0))
    {
        std::fprintf(stderr, "[rehearsal] frame %u at %.1f s, %s\n", presents,
                     std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count(), where().c_str());
        if (dir != nullptr && *dir != '\0')
            save(surface, std::string(dir) + "/frame-" + std::to_string(presents) + ".bmp");
    }
    return __real_wgpuSurfacePresent(surface);
}

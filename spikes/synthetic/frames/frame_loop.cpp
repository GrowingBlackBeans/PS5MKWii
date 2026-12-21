/*
 * PS5MKWii: frames on the screen from the whole product, before there is a game that draws any.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The synthetic game is four PowerPC instructions: it returns at once and draws nothing. So that aurora's whole way to the
 * screen is exercised, this runs just before the product shuts aurora down (--wrap=aurora_shutdown): GX commands, aurora's
 * frame worker, our WebGPU layer, RADV, VideoOut. Each frame is what a game's frame ends with: the framebuffer cleared
 * to a colour with GXSetCopyClear, then GXCopyDisp to the display.
 *
 * On the screen: red, green, blue, 4 s each (the order shows that no colour channels are swapped), then 12 s of a slow fade
 * (it shows that frames keep coming). Frames start on a 59.94 Hz clock, as the game's do. The log gets aurora's own
 * present timing every 4 s, and a last line: PASS when the display showed 59.94 frames a second, within 0.5.
 *
 * A [shaders] line says what shaders and pipelines cost this launch. The first launch of a build makes them (cold); the
 * next should read them back from /data (warm), but for the two or so that aurora prunes at startup and then needs. MKW_FRAME_SECTION, for the rehearsal only, shortens the 4 s.
 */
#include <aurora/aurora.h>
#include <aurora/gfx.h>
#include <dolphin/gx.h>
#include "ps5_webgpu.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <thread>

extern "C" void __real_aurora_shutdown();

namespace
{
using Clock = std::chrono::steady_clock;
constexpr std::chrono::nanoseconds kPeriod{16683333}; // 1001/60000 s
constexpr double kRate = 60000.0 / 1001.0;
const int kSection = [] { // frames, about 4 s
    const char *asked = std::getenv("MKW_FRAME_SECTION");
    const int frames = asked != nullptr ? std::atoi(asked) : 0;
    return frames > 0 ? frames : 240;
}();
const int kFrames = 6 * kSection;
constexpr int kWarmUp = 60; // the first second (pipelines being made) is not measured
constexpr uint16_t kWidth = 640, kHeight = 528; // the whole GX framebuffer

GXColor colour_of(int frame)
{
    switch (frame / kSection)
    {
    case 0:
        return {255, 0, 0, 255};
    case 1:
        return {0, 255, 0, 255};
    case 2:
        return {0, 0, 255, 255};
    default:
        break;
    }
    const auto wave = [frame](double phase) {
        return static_cast<uint8_t>(std::lround(127.5 + 127.5 * std::sin(frame * 0.02 + phase)));
    };
    return {wave(0.0), wave(2.094), wave(4.189), 255};
}

AuroraPresentTiming timing()
{
    AuroraPresentTiming t{};
    aurora_get_present_timing(&t);
    return t;
}

// What the driver has saved, in the folder ps5/product/data_home.c chose: how many files, how large.
void show_shaders()
{
    PS5WGPUCompileStats s{};
    ps5wgpu_compile_stats(&s);
    uintmax_t bytes = 0;
    int files = 0;
    if (const char *folder = std::getenv("MESA_SHADER_CACHE_DIR"))
    {
        std::error_code error;
        for (std::filesystem::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
            if (std::error_code size_error; it->is_regular_file(size_error))
            {
                const uintmax_t size = it->file_size(size_error);
                bytes += size_error ? 0 : size;
                ++files;
            }
    }
    std::cout << "[shaders] " << (s.shaders_loaded > s.shaders_translated ? "WARM" : "COLD") << " translated "
              << s.shaders_translated << ", loaded " << s.shaders_loaded << " in " << std::fixed << std::setprecision(1)
              << s.shader_ms << " ms; pipelines " << s.pipelines << " in " << s.pipeline_ms << " ms, slowest "
              << s.slowest_pipeline_ms << " ms; driver cache " << files << " files, " << bytes << " bytes" << std::endl;
}

void show_frames()
{
    const AuroraWindowSize size = aurora_get_window_size();
    std::cout << "[frames] display " << size.native_fb_width << "x" << size.native_fb_height << ", scale " << size.scale
              << ": " << kFrames << " frames, red, green, blue, then a fade" << std::endl;

    alignas(32) static uint8_t fifo[64 * 1024];
    int drawn = 0, refused = 0;
    uint64_t measured_from = 0;
    Clock::time_point measure_start{}, next = Clock::now();
    while (drawn < kFrames && refused < 1000)
    {
        aurora_update();
        if (!aurora_begin_frame())
        {
            ++refused;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        if (drawn == 0)
        {
            GXInit(fifo, sizeof(fifo));
            GXSetDispCopySrc(0, 0, kWidth, kHeight);
            GXSetDispCopyDst(kWidth, kHeight);
        }
        GXSetCopyClear(colour_of(drawn), 0xFFFFFF);
        GXCopyDisp(fifo, GX_TRUE); // aurora copies to its own texture: the address is unused
        aurora_end_frame();
        ++drawn;
        if (drawn == kWarmUp)
        {
            measured_from = timing().totalPresentCount;
            measure_start = Clock::now();
        }
        if (drawn % kSection == 0)
        {
            const AuroraPresentTiming t = timing();
            std::cout << "[frames] drawn " << drawn << ", presented " << t.totalPresentCount << "; last second "
                      << std::fixed << std::setprecision(2) << t.framesPerSecond << " fps, 95th percentile "
                      << t.p95FrameTimeMs << " ms, jitter " << t.jitterMs << " ms" << std::endl;
        }
        next += kPeriod;
        if (const auto now = Clock::now(); next < now) // late: carry on from now rather than rush
            next = now;
        std::this_thread::sleep_until(next);
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - measure_start).count();
    const uint64_t presented = timing().totalPresentCount - measured_from;
    const double rate = drawn > kWarmUp ? static_cast<double>(presented) / seconds : 0.0;
    std::cout << "[frames] " << (drawn == kFrames && std::fabs(rate - kRate) < 0.5 ? "PASS" : "FAIL") << " drawn " << drawn
              << ", refused " << refused << ", presented " << presented << " in " << std::fixed << std::setprecision(2)
              << seconds << " s: " << rate << " fps" << std::endl;
}
} // namespace

extern "C" void __wrap_aurora_shutdown()
{
    if (aurora_get_window() != nullptr) // null when the graphics never started
    {
        show_frames();
        show_shaders();
    }
    __real_aurora_shutdown();
}

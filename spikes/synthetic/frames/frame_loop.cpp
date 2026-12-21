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
 */
#include <aurora/aurora.h>
#include <aurora/gfx.h>
#include <dolphin/gx.h>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <thread>

extern "C" void __real_aurora_shutdown();

namespace
{
using Clock = std::chrono::steady_clock;
constexpr std::chrono::nanoseconds kPeriod{16683333}; // 1001/60000 s
constexpr double kRate = 60000.0 / 1001.0;
constexpr int kSection = 240; // frames, about 4 s
constexpr int kFrames = 6 * kSection;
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
        show_frames();
    __real_aurora_shutdown();
}

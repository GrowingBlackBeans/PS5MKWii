/*
 * PS5MKWii: stands in for the console's sound, pad and user libraries on the build machine, so that the shim's own PS5 code
 * (ps5/sdl/sdl_audio.cpp, sdl_gamepad.cpp) runs there. SPDX-License-Identifier: GPL-3.0-or-later
 *
 * By default nobody is signed in and there is no sound port. A check sets fake::console(). A whole program is driven by:
 *   FAKE_SCE_AUDIO=<file>   a sound port that plays in real time into <file> (raw 48 kHz stereo 16-bit)
 *   FAKE_SCE_PAD=<script>   one player with a pad: "<seconds>:<what is held>,..." with cross, circle, square, triangle, options,
 *                           up, down, left, right, l1, r1, r2 (joined by +), or nothing. "12:cross,12.2:" is a short press.
 *   FAKE_SCE_PADS=<file>    up to four players, driven while the program runs: line n is what player n holds now (same names, plus
 *                           stick-up, stick-down, stick-left, stick-right), "off" is a pad switched off, and a player with no line or
 *                           "-" is not signed in. Write it to a new file and rename it over the old one.
 * It shows that our code calls what it means to call; whether the console agrees is for a console run.
 */
#include "fake_sce.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

namespace sce = mkw::sce;
using Clock = std::chrono::steady_clock;

namespace
{
constexpr int first_user = 0x10000000;
const Clock::time_point g_start = Clock::now();
std::FILE *g_sound = nullptr;

sce::PadData holding(const std::string &names_held)
{
    static const std::map<std::string, uint32_t> names = {
        {"cross", sce::pad_cross}, {"circle", sce::pad_circle}, {"square", sce::pad_square}, {"triangle", sce::pad_triangle},
        {"options", sce::pad_options}, {"up", sce::pad_up}, {"down", sce::pad_down}, {"left", sce::pad_left},
        {"right", sce::pad_right}, {"l1", sce::pad_l1}, {"r1", sce::pad_r1}};
    sce::PadData state{};
    state.connected = names_held != "off";
    state.left_x = state.left_y = state.right_x = state.right_y = 128;
    std::stringstream held(names_held);
    for (std::string name; std::getline(held, name, '+');)
        if (name == "r2")
            state.r2 = 255;
        else if (name == "stick-left" || name == "stick-right")
            state.left_x = name == "stick-left" ? 0 : 255;
        else if (name == "stick-up" || name == "stick-down")
            state.left_y = name == "stick-up" ? 0 : 255;
        else if (const auto at = names.find(name); at != names.end())
            state.buttons |= at->second;
    return state;
}

sce::PadData scripted(const std::string &script)
{
    const double now = std::chrono::duration<double>(Clock::now() - g_start).count();
    std::string held;
    std::stringstream steps(script);
    for (std::string step; std::getline(steps, step, ',');)
    {
        const size_t colon = step.find(':');
        if (colon == std::string::npos || std::atof(step.c_str()) > now)
            break;
        held = step.substr(colon + 1);
    }
    return holding(held);
}

// FAKE_SCE_PADS, read anew each time; false without one
bool follow()
{
    const char *path = std::getenv("FAKE_SCE_PADS");
    if (path == nullptr || *path == '\0')
        return false;
    fake::Console &c = fake::console();
    std::ifstream file(path);
    for (int n = 0; n < sce::max_users; ++n)
    {
        std::string line;
        const bool here = static_cast<bool>(std::getline(file, line)) && line != "-";
        c.users[n] = here ? first_user + n : sce::no_user;
        if (here)
            c.pads[first_user + n] = holding(line);
        else
            c.pads.erase(first_user + n);
    }
    return true;
}
} // namespace

fake::Console &fake::console()
{
    static Console *c = [] {
        auto *made = new Console;
        if (std::getenv("FAKE_SCE_PAD") != nullptr)
            made->users[0] = first_user;
        if (const char *path = std::getenv("FAKE_SCE_AUDIO"))
        {
            g_sound = std::fopen(path, "wb");
            made->audio = g_sound != nullptr;
        }
        return made;
    }();
    return *c;
}
using fake::console;

extern "C" {
int sceUserServiceInitialize(void *) { return 0; }
int sceUserServiceGetLoginUserIdList(int users[sce::max_users])
{
    std::lock_guard hold(console().lock);
    follow();
    std::memcpy(users, console().users, sizeof(console().users));
    return 0;
}
int sceUserServiceGetInitialUser(int *user) { return *user = console().users[0], 0; }

int scePadInit(void) { return 0; }
int scePadOpen(int user, int type, int index, void *)
{
    std::lock_guard hold(console().lock);
    if (console().pads_refused)
        return static_cast<int>(0x80920001);
    ++console().open_pads;
    return type == 0 && index == 0 ? user - first_user + 1 : -1; // the handle: the user, seen from one
}
int scePadGetHandle(int user, int, int) { return user - first_user + 1; }
int scePadReadState(int handle, sce::PadData *data)
{
    std::lock_guard hold(console().lock);
    if (const char *script = std::getenv("FAKE_SCE_PAD"); !follow() && script != nullptr)
        return *data = scripted(script), 0;
    const auto pad = console().pads.find(first_user + handle - 1);
    *data = pad != console().pads.end() ? pad->second : sce::PadData{};
    return 0;
}
int scePadSetLightBar(int handle, const sce::PadColor *color)
{
    std::lock_guard hold(console().lock);
    return console().light[first_user + handle - 1] = *color, 0;
}
int scePadSetVibrationMode(int, int) { return 0; }
int scePadSetVibration(int handle, const sce::PadVibration *vibration)
{
    std::lock_guard hold(console().lock);
    return console().vibration[first_user + handle - 1] = *vibration, 0;
}
int scePadSetMotionSensorState(int, bool) { return 0; }
int scePadClose(int)
{
    std::lock_guard hold(console().lock);
    return --console().open_pads, 0;
}

int32_t sceAudioOutInit(void) { return 0; }
int32_t sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t frames, uint32_t rate, uint32_t format)
{
    std::lock_guard hold(console().lock);
    if (!console().audio || user != sce::system_user || type != 0 || index != 0 || frames != 256 || rate != 48000 || format != 1)
        return -1;
    ++console().open_ports;
    return 1;
}
int32_t sceAudioOutOutput(int32_t, const void *samples)
{
    static Clock::time_point next = Clock::now();
    next = std::max(next, Clock::now() - std::chrono::milliseconds(20)) + std::chrono::nanoseconds(1'000'000'000LL * 256 / 48000);
    std::this_thread::sleep_until(next);
    std::lock_guard hold(console().lock);
    if (console().audio_breaks)
        return static_cast<int32_t>(0x80260005);
    if (g_sound != nullptr)
        std::fwrite(samples, 4, 256, g_sound);
    else
        console().played.insert(console().played.end(), static_cast<const int16_t *>(samples), static_cast<const int16_t *>(samples) + 512);
    return 256;
}
int32_t sceAudioOutClose(int32_t)
{
    std::lock_guard hold(console().lock);
    if (g_sound != nullptr)
        std::fflush(g_sound);
    return --console().open_ports, 0;
}
}

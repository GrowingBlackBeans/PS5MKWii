// PS5MKWii: what a check on the build machine can set and see of the stand-in console (fake_sce.cpp).
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "../../ps5/sdl/sce_devices.hpp"

#include <map>
#include <mutex>
#include <vector>

namespace fake
{
struct Console
{
    std::recursive_mutex lock;
    int users[mkw::sce::max_users] = {-1, -1, -1, -1};
    std::map<int, mkw::sce::PadData> pads; // by user; a user with none has no pad connected
    std::map<int, mkw::sce::PadVibration> vibration;
    std::map<int, mkw::sce::PadColor> light;
    int open_pads = 0;
    bool pads_refused = false;   // whether opening a pad fails
    bool audio = false;          // whether the sound port opens
    bool audio_breaks = false;   // whether it then fails
    int open_ports = 0;
    std::vector<int16_t> played; // 48 kHz stereo
};
Console &console();
} // namespace fake

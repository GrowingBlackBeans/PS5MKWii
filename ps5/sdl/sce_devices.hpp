/*
 * PS5MKWii SDL shim: the console's own libraries for sound, controllers and who is signed in.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Function signatures, the pad's data layout, button bits and constants are those of ps5-payload-dev's PS5 port of SDL
 * (github.com/ps5-payload-dev/SDL, ee4c47d: src/joystick/ps5/SDL_ps5joystick.h, src/audio/ps5/SDL_ps5audio.h; zlib licence,
 * Copyright (C) 1997-2015 Sam Lantinga). On the build machine tools/fake-sce stands in for the libraries.
 */
#pragma once

#include <cstddef>
#include <cstdint>

namespace mkw::sce
{
enum PadButton : uint32_t
{
    pad_l3 = 0x0002,
    pad_r3 = 0x0004,
    pad_options = 0x0008,
    pad_up = 0x0010,
    pad_right = 0x0020,
    pad_down = 0x0040,
    pad_left = 0x0080,
    pad_l1 = 0x0400,
    pad_r1 = 0x0800,
    pad_triangle = 0x1000,
    pad_circle = 0x2000,
    pad_cross = 0x4000,
    pad_square = 0x8000,
    pad_touch_pad = 0x100000,
    pad_intercepted = 0x80000000, // the system has the pad (its own menu is open): nothing here is for the game
};

struct PadData
{
    uint32_t buttons;
    uint8_t left_x, left_y, right_x, right_y;
    uint8_t l2, r2;
    uint16_t padding;
    float orientation[4];
    float angular_velocity[3]; // rad/s
    float acceleration[3];     // g
    uint8_t touch[24];
    uint8_t connected;
    uint64_t timestamp;
    uint8_t extension[16];
    uint8_t connected_count;
    uint8_t unknown[15];
    uint8_t slack[136]; // ours: room, should a firmware write a longer record
};
static_assert(offsetof(PadData, connected) == 76 && offsetof(PadData, timestamp) == 80 && offsetof(PadData, slack) == 120);

struct PadColor
{
    uint8_t r, g, b, a;
};
struct PadVibration
{
    uint8_t large_motor, small_motor;
};

constexpr int max_users = 4; // signed in at once
constexpr int no_user = -1;
constexpr int system_user = 0xFF;
constexpr int pad_port_standard = 0;
constexpr int pad_vibration_compatible = 2; // two motors, as on earlier pads
constexpr uint32_t error_pad_already_opened = 0x80920004;
constexpr uint32_t error_user_already_initialized = 0x80960003;
constexpr uint32_t error_audio_already_initialized = 0x8026000E;
constexpr int audio_port_main = 0;
constexpr uint32_t audio_s16_stereo = 1;
} // namespace mkw::sce

extern "C" {
int sceUserServiceInitialize(void *params);
int sceUserServiceGetLoginUserIdList(int users[mkw::sce::max_users]);
int sceUserServiceGetInitialUser(int *user);

int scePadInit(void);
int scePadOpen(int user, int type, int index, void *param);
int scePadGetHandle(int user, int type, int index);
int scePadReadState(int handle, mkw::sce::PadData *data);
int scePadSetLightBar(int handle, const mkw::sce::PadColor *color);
int scePadSetVibrationMode(int handle, int mode);
int scePadSetVibration(int handle, const mkw::sce::PadVibration *vibration);
int scePadSetMotionSensorState(int handle, bool enabled);
int scePadClose(int handle);

int32_t sceAudioOutInit(void);
int32_t sceAudioOutOpen(int32_t user, int32_t type, int32_t index, uint32_t frames, uint32_t rate, uint32_t format);
int32_t sceAudioOutOutput(int32_t handle, const void *samples); // waits until the port can take them
int32_t sceAudioOutClose(int32_t handle);
}

/*
 * PS5MKWii SDL shim: the SDL3 calls WiiCompiled and aurora make, implemented for the PS5.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Compiled against SDL 3.4.10's own public headers (the version WiiCompiled pins), so every signature and struct
 * layout is checked against the real library. Behaviour follows SDL's source where callers can see it; the
 * PS5-specific choices are listed in ps5/sdl/map.tsv. Some names and tables mirror SDL's (zlib licence,
 * Copyright (C) 1997-2026 Sam Lantinga).
 */
#pragma once

#include <SDL3/SDL.h>

#include <cstdint>
#include <string>

namespace mkw::sdl
{
// Errors: SDL keeps one message per thread.
bool set_error(const char *fmt, ...) SDL_PRINTF_VARARG_FUNC(1);
bool invalid_param(const char *name);
bool unsupported();
void clear_error();

// Properties, for the shim's own objects (windows, gamepads).
Sint64 get_number_property(SDL_PropertiesID props, const char *name, Sint64 default_value);
const char *get_string_property(SDL_PropertiesID props, const char *name, const char *default_value);

// Events. Device modules register a pump: SDL_PollEvent and SDL_WaitEvent call every pump first, as SDL pumps the
// OS, and a pump pushes what changed (a pad connected, a button) with push_event.
using Pump = void (*)();
void add_pump(Pump pump);
bool push_event(SDL_Event &event);

// Gamepads (sdl_gamepad.cpp): finds the pads already on, and from then on follows them from the event pump.
void start_gamepads();
void stop_gamepads();

// Time since the shim started, as SDL_GetTicksNS.
Uint64 ticks_ns();

// Video: the one display and the one window the PS5 has.
SDL_Window *only_window();

// The PS5's writable folder (port_config.json's console_storage): the first of /data, /mnt/ext1, /mnt/ext0,
// /mnt/usb0 that can be written, then ps5mkwii/. The build machine uses $HOME/.local/share/ps5mkwii/ instead.
const std::string &writable_root();
} // namespace mkw::sdl

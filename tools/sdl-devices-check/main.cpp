/*
 * PS5MKWii: checks the SDL shim's sound and pads (ps5/sdl) against a stand-in console (tools/fake-sce), on the build machine.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "../fake-sce/fake_sce.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace sce = mkw::sce;
static int checks, failures;
#define CHECK(cond, ...) \
    do { ++checks; if (!(cond)) { ++failures; std::printf("FAILED line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static constexpr int alice = 0x10000000, bob = 0x10000001;
static fake::Console &con = fake::console();
static void sleep_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static sce::PadData rest()
{
    sce::PadData d{};
    d.connected = 1;
    d.left_x = d.left_y = d.right_x = d.right_y = 128;
    return d;
}
static void set_pad(int user, const sce::PadData &d) { std::lock_guard hold(con.lock); con.pads[user] = d; }
static void set_users(int a, int b) { std::lock_guard hold(con.lock); con.users[0] = a, con.users[1] = b; }

static std::vector<SDL_Event> events()
{
    std::vector<SDL_Event> all;
    for (SDL_Event e; SDL_PollEvent(&e);) all.push_back(e);
    return all;
}
static int count(const std::vector<SDL_Event> &all, Uint32 type) { return static_cast<int>(std::count_if(all.begin(), all.end(), [=](const SDL_Event &e) { return e.type == type; })); }

static void pads()
{
    set_users(alice, -1);
    set_pad(alice, rest());
    CHECK(SDL_Init(SDL_INIT_GAMEPAD), "init");
    int n = 0;
    SDL_JoystickID *ids = SDL_GetGamepads(&n);
    CHECK(n == 1 && ids[0] != 0 && ids[1] == 0, "one pad at start, got %d", n);
    const SDL_JoystickID first = ids[0];
    SDL_free(ids);
    auto seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_ADDED) == 1 && count(seen, SDL_EVENT_JOYSTICK_ADDED) == 1, "added events");
    CHECK(SDL_GetGamepadFromID(first) == nullptr, "not open yet");

    // not open: a press makes no event, as in SDL
    auto d = rest(); d.buttons = sce::pad_cross; set_pad(alice, d);
    CHECK(events().empty(), "no events from a pad that is not open");
    set_pad(alice, rest()); events();

    SDL_Gamepad *pad = SDL_OpenGamepad(first);
    CHECK(pad != nullptr && SDL_GetGamepadFromID(first) == pad && SDL_GetGamepadID(pad) == first, "open");
    CHECK(SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5 && SDL_GetGamepadVendor(pad) == 0x054C, "type and vendor");
    CHECK(SDL_GetGamepadSerial(pad) == nullptr, "no serial number, ever");
    CHECK(SDL_GetGamepadPlayerIndex(pad) == 0, "first player");
    Uint16 vendor, product, version, crc;
    SDL_GetJoystickGUIDInfo(SDL_GetGamepadGUIDForID(first), &vendor, &product, &version, &crc);
    CHECK(vendor == 0x054C && product == 0x0CE6, "guid %04x %04x", vendor, product);
    CHECK(SDL_GetBooleanProperty(SDL_GetGamepadProperties(pad), SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false), "can rumble");
    CHECK(SDL_GetNumJoystickAxes(SDL_GetGamepadJoystick(pad)) == 6, "axes");
    char *mapping = SDL_GetGamepadMappingForID(first);
    CHECK(mapping != nullptr && std::strstr(mapping, "a:b0,") != nullptr, "mapping");
    SDL_free(mapping);

    // every button, one at a time
    const struct { uint32_t bit; SDL_GamepadButton button; } buttons[] = {
        {sce::pad_cross, SDL_GAMEPAD_BUTTON_SOUTH}, {sce::pad_circle, SDL_GAMEPAD_BUTTON_EAST}, {sce::pad_square, SDL_GAMEPAD_BUTTON_WEST},
        {sce::pad_triangle, SDL_GAMEPAD_BUTTON_NORTH}, {sce::pad_options, SDL_GAMEPAD_BUTTON_START}, {sce::pad_l1, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
        {sce::pad_r1, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER}, {sce::pad_l3, SDL_GAMEPAD_BUTTON_LEFT_STICK}, {sce::pad_r3, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
        {sce::pad_up, SDL_GAMEPAD_BUTTON_DPAD_UP}, {sce::pad_down, SDL_GAMEPAD_BUTTON_DPAD_DOWN}, {sce::pad_left, SDL_GAMEPAD_BUTTON_DPAD_LEFT},
        {sce::pad_right, SDL_GAMEPAD_BUTTON_DPAD_RIGHT}, {sce::pad_touch_pad, SDL_GAMEPAD_BUTTON_TOUCHPAD}};
    for (const auto &b : buttons)
    {
        d = rest(); d.buttons = b.bit; set_pad(alice, d);
        seen = events();
        CHECK(seen.size() == 1 && seen[0].type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && seen[0].gbutton.button == b.button && seen[0].gbutton.which == first,
              "press %d", b.button);
        int held = 0;
        for (int i = 0; i < SDL_GAMEPAD_BUTTON_COUNT; ++i) held += SDL_GetGamepadButton(pad, static_cast<SDL_GamepadButton>(i));
        CHECK(held == 1 && SDL_GetGamepadButton(pad, b.button), "only %d held", b.button);
        set_pad(alice, rest());
        seen = events();
        CHECK(seen.size() == 1 && seen[0].type == SDL_EVENT_GAMEPAD_BUTTON_UP && !SDL_GetGamepadButton(pad, b.button), "release %d", b.button);
    }

    // sticks and triggers: ends, middle, direction
    d = rest(); d.left_x = 0; d.left_y = 255; d.l2 = 255; set_pad(alice, d); events();
    CHECK(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTX) == -32768, "stick left");
    CHECK(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFTY) == 32767, "stick down is positive");
    CHECK(std::abs(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHTX)) < 300, "stick at rest");
    CHECK(SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == 32767 && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) == 0, "triggers");
    CHECK(SDL_GetJoystickAxis(SDL_GetGamepadJoystick(pad), 5) == -32768, "a joystick's trigger starts at the bottom");

    // the system's menu is open: let go of everything
    d.buttons = sce::pad_cross | sce::pad_intercepted; set_pad(alice, d); events();
    CHECK(!SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH) && SDL_GetGamepadAxis(pad, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) == 0, "intercepted");
    set_pad(alice, rest()); events();

    // rumble ends by itself; light
    CHECK(SDL_RumbleGamepad(pad, 0xFFFF, 0x8000, 60) && con.vibration[alice].large_motor == 255 && con.vibration[alice].small_motor == 128, "rumble");
    events(); CHECK(con.vibration[alice].large_motor == 255, "still rumbling");
    sleep_ms(80); events(); CHECK(con.vibration[alice].large_motor == 0 && con.vibration[alice].small_motor == 0, "rumble over");
    CHECK(SDL_SetGamepadLED(pad, 1, 2, 3) && con.light[alice].g == 2, "light");

    // motion
    d = rest(); d.acceleration[1] = 1; d.angular_velocity[2] = 2; set_pad(alice, d);
    float v[3];
    CHECK(SDL_GamepadHasSensor(pad, SDL_SENSOR_GYRO) && SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_GYRO, true) && SDL_SetGamepadSensorEnabled(pad, SDL_SENSOR_ACCEL, true), "sensors on");
    events();
    CHECK(SDL_GetGamepadSensorData(pad, SDL_SENSOR_ACCEL, v, 3) && std::abs(v[1] - 9.80665f) < 1e-4f, "gravity %f", v[1]);
    CHECK(SDL_GetGamepadSensorData(pad, SDL_SENSOR_GYRO, v, 3) && v[2] == 2, "turning");

    // a second player signs in, with a pad
    { std::lock_guard hold(con.lock); con.pads_refused = true; }
    set_pad(bob, rest()); set_users(alice, bob); sleep_ms(1050);
    CHECK(events().empty(), "a second player whose pad the console refuses still got a controller");
    { std::lock_guard hold(con.lock); con.pads_refused = false; }
    sleep_ms(1050); // the next look at who is signed in tries again
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_ADDED) == 1, "second pad");
    ids = SDL_GetGamepads(&n);
    CHECK(n == 2, "two pads, got %d", n);
    const SDL_JoystickID second = n == 2 ? ids[1] : 0;
    SDL_free(ids);
    SDL_Gamepad *pad2 = SDL_OpenGamepad(second);
    CHECK(pad2 != nullptr && SDL_GetGamepadPlayerIndex(pad2) == 1, "second player");
    d = rest(); d.buttons = sce::pad_circle; set_pad(bob, d); events();
    CHECK(SDL_GetGamepadButton(pad2, SDL_GAMEPAD_BUTTON_EAST) && !SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_EAST), "each pad is its own");
    CHECK(SDL_SetGamepadPlayerIndex(pad2, 0) && SDL_GetGamepadPlayerIndex(pad2) == 0 && SDL_GetGamepadPlayerIndex(pad) == -1, "taking a number");

    // the first pad switches off with a button held, while open; then comes back as a new pad
    SDL_SetGamepadPlayerIndex(pad2, 1); SDL_SetGamepadPlayerIndex(pad, 0);
    d = rest(); d.buttons = sce::pad_cross; set_pad(alice, d); events();
    const auto silence = [&] { std::lock_guard hold(con.lock); con.pads.erase(alice); };
    silence();
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_REMOVED) == 0 && count(seen, SDL_EVENT_GAMEPAD_BUTTON_UP) == 1, "a short silence keeps the pad, with nothing held");
    sleep_ms(300); events(); set_pad(alice, d);
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_ADDED) == 0 && count(seen, SDL_EVENT_GAMEPAD_BUTTON_DOWN) == 1 && SDL_IsGamepad(first), "and it carries on as the same pad");
    silence(); events(); sleep_ms(1300);
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_REMOVED) == 0, "still kept: each silence is counted from its own start");
    sleep_ms(300);
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_REMOVED) == 1, "removed after 1.5 s of silence");
    CHECK(!SDL_IsGamepad(first) && SDL_GetGamepadName(pad) != nullptr && !SDL_GetGamepadButton(pad, SDL_GAMEPAD_BUTTON_SOUTH), "usable until closed");
    SDL_CloseGamepad(pad);
    CHECK(SDL_GetGamepadFromID(first) == nullptr && SDL_GetGamepadName(pad) == nullptr, "gone once closed");
    set_pad(alice, rest());
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_ADDED) == 1 && seen[0].jdevice.which > second, "back under a new id");
    CHECK(SDL_GetGamepadPlayerIndexForID(seen[0].jdevice.which) == 0, "and is the first player again");

    // everyone signs out
    set_users(-1, -1); sleep_ms(1050);
    seen = events();
    CHECK(count(seen, SDL_EVENT_GAMEPAD_REMOVED) == 2 && con.open_pads == 0, "signed out, %d still open", con.open_pads);
    SDL_CloseGamepad(pad2);
    SDL_Quit();
}

// How much of a tone is in the left channel, and how much is not.
static void measure(const std::vector<int16_t> &pcm, double hz, double &tone, double &rest_of)
{
    size_t from = 0;
    while (from < pcm.size() / 2 && std::abs(pcm[from * 2]) < 500) ++from;
    from += 2400; // past the start
    const size_t n = 9600;
    if (from + n > pcm.size() / 2) { tone = 0, rest_of = 1e9; return; }
    double s = 0, c = 0, all = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const double x = pcm[(from + i) * 2], a = 2 * 3.14159265358979 * hz * static_cast<double>(i) / 48000;
        s += x * std::sin(a), c += x * std::cos(a), all += x * x;
    }
    tone = 2 * std::sqrt(s * s + c * c) / n;
    rest_of = std::sqrt(std::max(0.0, all / n - tone * tone / 2));
}

static void tone(int rate, double hz, int channels)
{
    { std::lock_guard hold(con.lock); con.audio = true; con.played.clear(); }
    const SDL_AudioSpec spec{SDL_AUDIO_S16LE, channels, rate};
    SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    CHECK(stream != nullptr && con.open_ports == 1, "open at %d", rate);
    std::vector<int16_t> pcm(static_cast<size_t>(rate / 2 * channels));
    for (int i = 0; i < rate / 2; ++i)
        for (int ch = 0; ch < channels; ++ch)
            pcm[static_cast<size_t>(i * channels + ch)] = static_cast<int16_t>(ch == 0 ? std::lrint(12000 * std::sin(2 * 3.14159265358979 * hz * i / rate)) : 0);
    const int bytes = static_cast<int>(pcm.size() * 2);
    CHECK(SDL_GetAudioStreamQueued(stream) == 0, "empty at first: %d", SDL_GetAudioStreamQueued(stream));
    CHECK(SDL_PutAudioStreamData(stream, pcm.data(), bytes) && SDL_GetAudioStreamQueued(stream) >= bytes - 23 * channels * 2, "queued %d of %d", SDL_GetAudioStreamQueued(stream), bytes);
    sleep_ms(30);
    CHECK(con.played.empty(), "paused until resumed");
    const auto start = std::chrono::steady_clock::now();
    CHECK(SDL_ResumeAudioStreamDevice(stream), "resume");
    while (SDL_GetAudioStreamQueued(stream) > 0 && std::chrono::steady_clock::now() - start < std::chrono::seconds(2)) sleep_ms(1);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(took > 0.44 && took < 0.60, "half a second took %.3f s", took);
    sleep_ms(20);
    double level, other;
    { std::lock_guard hold(con.lock); measure(con.played, hz, level, other); }
    std::printf("  %5d Hz %d ch, tone %5.0f Hz: level %.1f of 12000, everything else %.2f (%.0f dB down)\n", rate, channels, hz, level, other, 20 * std::log10(level / 1.41421 / std::max(other, 1e-3)));
    CHECK(std::abs(level - 12000) < 400 && other < 40, "tone");
    if (channels == 2)
    {
        std::lock_guard hold(con.lock);
        int right = 0;
        for (size_t i = 1; i < con.played.size(); i += 2) right = std::max(right, std::abs(con.played[i]));
        CHECK(right == 0, "left stays left");
        CHECK(con.played[con.played.size() - 2] == 0, "silence when nothing is queued");
    }
    SDL_DestroyAudioStream(stream);
    CHECK(con.open_ports == 0, "port closed");
}

static void sound()
{
    tone(32000, 1000, 2);
    tone(32000, 9000, 2);
    tone(48000, 1000, 2);
    tone(32000, 440, 1);

    const SDL_AudioSpec spec{SDL_AUDIO_S16LE, 2, 32000};
    std::vector<int16_t> loud(6400, 10000);
    // volume
    { std::lock_guard hold(con.lock); con.played.clear(); }
    SDL_AudioStream *stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    CHECK(SDL_SetAudioStreamGain(stream, 0.5f) && !SDL_SetAudioStreamGain(stream, -1), "gain");
    SDL_PutAudioStreamData(stream, loud.data(), static_cast<int>(loud.size() * 2));
    SDL_ResumeAudioStreamDevice(stream);
    sleep_ms(70);
    { std::lock_guard hold(con.lock); CHECK(con.played.size() > 3000 && std::abs(con.played[3000] - 5000) <= 2, "half volume"); }
    // the port fails in the middle: the stream keeps its pace, silently
    { std::lock_guard hold(con.lock); con.audio_breaks = true; }
    const auto start = std::chrono::steady_clock::now();
    SDL_PutAudioStreamData(stream, loud.data(), static_cast<int>(loud.size() * 2));
    while (SDL_GetAudioStreamQueued(stream) > 0 && std::chrono::steady_clock::now() - start < std::chrono::seconds(1)) sleep_ms(1);
    const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(took > 0.07 && took < 0.2, "goes on at its pace: %.3f s", took);
    SDL_DestroyAudioStream(stream);
    // no port at all: the same
    { std::lock_guard hold(con.lock); con.audio = con.audio_breaks = false; }
    stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    CHECK(stream != nullptr && SDL_PutAudioStreamData(stream, loud.data(), 6400) && SDL_ResumeAudioStreamDevice(stream), "opens without a port");
    sleep_ms(100);
    CHECK(SDL_GetAudioStreamQueued(stream) == 0, "and uses up what it is given");
    CHECK(!SDL_PutAudioStreamData(stream, loud.data(), 3), "partial frames refused");
    SDL_DestroyAudioStream(stream);
    SDL_DestroyAudioStream(nullptr);
    CHECK(con.open_ports == 0, "ports closed: %d", con.open_ports);
}

int main()
{
    pads();
    sound();
    std::printf("SDL devices check: %d of %d checks passed\n", checks - failures, checks);
    return failures != 0;
}

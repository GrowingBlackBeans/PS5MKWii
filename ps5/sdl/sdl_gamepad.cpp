/*
 * PS5MKWii SDL shim: gamepads and joysticks (SDL_gamepad.h, SDL_joystick.h) on the console's libScePad.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A pad belongs to a signed-in player: up to four, one pad each. Every event pump reads each player's pad, so a pad that is
 * switched on or off, or a player who signs in or out, arrives as SDL's added and removed events. The handling of player
 * numbers, rumble that ends by itself and a pad removed while still open follows SDL 3.4.10's SDL_joystick.c.
 *
 * Every pad is called "DualSense Wireless Controller" and has no serial number: WiiCompiled writes names and serials into
 * its log and settings, and nothing that identifies a player or their pad may go there. Its "path" is the slot, 0 to 3.
 */
#include "sce_devices.hpp"
#include "sdl_internal.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

using namespace mkw::sdl;
namespace sce = mkw::sce;

namespace
{
constexpr const char *pad_name = "DualSense Wireless Controller";
constexpr Uint16 pad_vendor = 0x054C, pad_product = 0x0CE6;
// Bluetooth, no name CRC, vendor, product, version: SDL's layout, read back by SDL_GetJoystickGUIDInfo
constexpr SDL_GUID pad_guid = {{0x05, 0, 0, 0, 0x4C, 0x05, 0, 0, 0xE6, 0x0C, 0, 0, 0x00, 0x81, 0, 0}};
constexpr float standard_gravity = SDL_STANDARD_GRAVITY;

struct Pad
{
    SDL_JoystickID id = 0;
    int slot = 0; // index in g_players
    int handle = -1;
    int opened = 0; // SDL_OpenGamepad and SDL_OpenJoystick calls not yet closed
    bool attached = true;
    sce::PadData state{};
    SDL_PropertiesID properties = 0;
    bool gyro = false, accel = false;
    sce::PadVibration rumble{};
    Uint64 rumble_ends = 0; // 0: until told otherwise
};

struct Player
{
    int user = sce::no_user;
    int handle = -1;
    Pad *pad = nullptr; // while its pad is connected
    Uint64 silent_since = 0; // its pad stopped answering then; 0 while it answers
    bool refused = false;    // opening its pad failed, and the log says so
};

std::recursive_mutex g_lock;
bool g_started = false, g_usable = false;
Uint64 g_next_user_check = 0;
SDL_JoystickID g_next_id = 1;
std::array<Player, sce::max_users> g_players;
std::vector<std::unique_ptr<Pad>> g_pads; // connected ones, and removed ones still open
std::vector<SDL_JoystickID> g_player_index;
int g_signed_in = -1, g_list_result = 0; // as last written to the log

// How long a pad may stop answering before it counts as disconnected: both first launches (runs 2026-12-24/01 and 02) lost
// it just before a race loaded. Until then nothing is held down, and the game keeps its controller.
constexpr Uint64 pad_grace_ns = 1500 * SDL_NS_PER_MS;

constexpr struct
{
    SDL_GamepadButton button;
    uint32_t bit;
} button_map[] = {
    {SDL_GAMEPAD_BUTTON_SOUTH, sce::pad_cross},          {SDL_GAMEPAD_BUTTON_EAST, sce::pad_circle},
    {SDL_GAMEPAD_BUTTON_WEST, sce::pad_square},          {SDL_GAMEPAD_BUTTON_NORTH, sce::pad_triangle},
    {SDL_GAMEPAD_BUTTON_START, sce::pad_options},        {SDL_GAMEPAD_BUTTON_LEFT_STICK, sce::pad_l3},
    {SDL_GAMEPAD_BUTTON_RIGHT_STICK, sce::pad_r3},       {SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, sce::pad_l1},
    {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, sce::pad_r1},    {SDL_GAMEPAD_BUTTON_DPAD_UP, sce::pad_up},
    {SDL_GAMEPAD_BUTTON_DPAD_DOWN, sce::pad_down},       {SDL_GAMEPAD_BUTTON_DPAD_LEFT, sce::pad_left},
    {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, sce::pad_right},     {SDL_GAMEPAD_BUTTON_TOUCHPAD, sce::pad_touch_pad},
};

bool pressed(const sce::PadData &state, SDL_GamepadButton button)
{
    for (const auto &m : button_map)
        if (m.button == button)
            return (state.buttons & m.bit) != 0;
    return false; // the Create, PS and microphone buttons are the system's
}

// A pad's bytes as SDL's PS5 driver scales them: 0..255 to -32768..32767.
Sint16 joystick_axis(const sce::PadData &state, int axis)
{
    const Uint8 values[] = {state.left_x, state.left_y, state.right_x, state.right_y, state.l2, state.r2};
    return static_cast<Sint16>(values[axis] * 257 - 32768);
}

// As a gamepad's axis: the same, but a trigger goes from 0 to 32767.
Sint16 gamepad_axis(const sce::PadData &state, int axis)
{
    const int value = joystick_axis(state, axis);
    return static_cast<Sint16>(axis >= SDL_GAMEPAD_AXIS_LEFT_TRIGGER ? (value + 32768) / 2 : value);
}

sce::PadData at_rest()
{
    sce::PadData state{};
    state.left_x = state.left_y = state.right_x = state.right_y = 128;
    return state;
}

Pad *find(SDL_JoystickID id)
{
    for (auto &p : g_pads)
        if (p->id == id)
            return p.get();
    return nullptr;
}

Pad *connected(SDL_JoystickID id)
{
    Pad *p = find(id);
    return p != nullptr && p->attached ? p : nullptr;
}

// SDL_Gamepad and SDL_Joystick are the same object here; a handle is checked before use, as SDL does.
template <typename Handle> Pad *from(Handle *handle)
{
    for (auto &p : g_pads)
        if (reinterpret_cast<Handle *>(p.get()) == handle && p->opened > 0)
            return p.get();
    return nullptr;
}
Pad *gamepad_or_error(SDL_Gamepad *gamepad)
{
    Pad *p = from(gamepad);
    if (p == nullptr)
        invalid_param("gamepad");
    return p;
}
Pad *joystick_or_error(SDL_Joystick *joystick)
{
    Pad *p = from(joystick);
    if (p == nullptr)
        invalid_param("joystick");
    return p;
}

int player_index_of(SDL_JoystickID id)
{
    const auto at = std::find(g_player_index.begin(), g_player_index.end(), id);
    return at == g_player_index.end() || id == 0 ? -1 : static_cast<int>(at - g_player_index.begin());
}

void set_player_index(SDL_JoystickID id, int index)
{
    const int old = player_index_of(id);
    if (old == index)
        return;
    if (old >= 0)
        g_player_index[static_cast<size_t>(old)] = 0;
    if (index < 0)
        return;
    if (static_cast<size_t>(index) >= g_player_index.size())
        g_player_index.resize(static_cast<size_t>(index) + 1, 0);
    g_player_index[static_cast<size_t>(index)] = id; // whoever had it no longer has a number
}

void vibrate(Pad &p, sce::PadVibration v)
{
    if (v.large_motor == p.rumble.large_motor && v.small_motor == p.rumble.small_motor)
        return;
    p.rumble = v;
    if (p.attached)
        scePadSetVibration(p.handle, &v);
}

void forget_if_unused(Pad *p)
{
    if (p->attached || p->opened > 0)
        return;
    if (p->properties != 0)
        SDL_DestroyProperties(p->properties);
    std::erase_if(g_pads, [p](const auto &x) { return x.get() == p; });
}

using Events = std::vector<SDL_Event>;

void device_event(Events &events, SDL_EventType joystick, SDL_EventType gamepad, SDL_JoystickID id)
{
    SDL_Event e{};
    e.jdevice.type = joystick;
    e.jdevice.which = id;
    events.push_back(e);
    e = {};
    e.gdevice.type = gamepad;
    e.gdevice.which = id;
    events.push_back(e);
}

void attach(int slot, Events &events)
{
    auto pad = std::make_unique<Pad>();
    pad->id = g_next_id++;
    pad->slot = slot;
    pad->handle = g_players[static_cast<size_t>(slot)].handle;
    pad->state = at_rest();
    g_players[static_cast<size_t>(slot)].pad = pad.get();
    const auto free_index = std::find(g_player_index.begin(), g_player_index.end(), SDL_JoystickID{0});
    set_player_index(pad->id, static_cast<int>(free_index - g_player_index.begin()));
    std::fprintf(stderr, "[pad] controller connected (slot %d)\n", slot);
    device_event(events, SDL_EVENT_JOYSTICK_ADDED, SDL_EVENT_GAMEPAD_ADDED, pad->id);
    g_pads.push_back(std::move(pad));
}

// What changed since the last reading, as events. SDL reports a pad's buttons only while it is open.
void update(Pad &p, const sce::PadData &now, Events &events)
{
    const sce::PadData before = p.state;
    p.state = now;
    if (p.opened == 0)
        return;
    for (int axis = 0; axis < SDL_GAMEPAD_AXIS_COUNT; ++axis)
        if (gamepad_axis(before, axis) != gamepad_axis(now, axis))
        {
            SDL_Event e{};
            e.gaxis.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
            e.gaxis.which = p.id;
            e.gaxis.axis = static_cast<Uint8>(axis);
            e.gaxis.value = gamepad_axis(now, axis);
            events.push_back(e);
        }
    for (const auto &m : button_map)
        if (((before.buttons ^ now.buttons) & m.bit) != 0)
        {
            const bool down = (now.buttons & m.bit) != 0;
            SDL_Event e{};
            e.gbutton.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
            e.gbutton.which = p.id;
            e.gbutton.button = static_cast<Uint8>(m.button);
            e.gbutton.down = down;
            events.push_back(e);
        }
}

void detach(Player &player, Events &events)
{
    Pad *p = player.pad;
    if (p == nullptr)
        return;
    update(*p, at_rest(), events); // nothing stays held down
    p->attached = false;
    p->rumble = {};
    p->rumble_ends = 0;
    player.pad = nullptr;
    player.silent_since = 0;
    set_player_index(p->id, -1);
    std::fprintf(stderr, "[pad] controller disconnected (slot %d)\n", p->slot);
    device_event(events, SDL_EVENT_JOYSTICK_REMOVED, SDL_EVENT_GAMEPAD_REMOVED, p->id);
    forget_if_unused(p);
}

void open_pad(Player &player)
{
    const int user = player.user;
    player.handle = scePadOpen(user, sce::pad_port_standard, 0, nullptr);
    if (static_cast<uint32_t>(player.handle) == sce::error_pad_already_opened)
        player.handle = scePadGetHandle(user, sce::pad_port_standard, 0);
    if (player.handle < 0) // tried again at the next check: a player may join while the game runs
    {
        if (!player.refused)
            std::fprintf(stderr, "[pad] a player's controller cannot be opened (0x%08x)\n", static_cast<unsigned>(player.handle));
        player.refused = true;
        return;
    }
    player.refused = false;
    scePadSetVibrationMode(player.handle, sce::pad_vibration_compatible);
}

void sign_out(Player &player, Events &events)
{
    detach(player, events);
    if (player.handle >= 0)
        scePadClose(player.handle);
    player = {};
}

void check_players(Events &events)
{
    std::array<int, sce::max_users> users;
    users.fill(sce::no_user);
    const int result = sceUserServiceGetLoginUserIdList(users.data());
    if (result != g_list_result)
        std::fprintf(stderr, "[pad] list of signed-in players: result 0x%08x\n", static_cast<unsigned>(result));
    g_list_result = result;
    if (result != 0)
    {
        users.fill(sce::no_user);
        if (sceUserServiceGetInitialUser(&users[0]) != 0) // at least whoever started the app
            return;
    }
    const auto listed = [&](int user) { return std::find(users.begin(), users.end(), user) != users.end(); };
    for (Player &player : g_players)
        if (player.user != sce::no_user && !listed(player.user))
            sign_out(player, events);
    for (int user : users)
    {
        const auto same = [user](const Player &p) { return p.user == user; };
        if (user == sce::no_user || std::any_of(g_players.begin(), g_players.end(), same))
            continue;
        const auto free = std::find_if(g_players.begin(), g_players.end(), [](const Player &p) { return p.user == sce::no_user; });
        if (free != g_players.end())
            free->user = user;
    }
    int signed_in = 0;
    for (Player &player : g_players)
        if (player.user != sce::no_user)
        {
            ++signed_in;
            if (player.handle < 0)
                open_pad(player);
        }
    if (signed_in != g_signed_in) // how many, never who
        std::fprintf(stderr, "[pad] players signed in: %d\n", signed_in);
    g_signed_in = signed_in;
}

void pump()
{
    Events events;
    {
        std::lock_guard hold(g_lock);
        if (!g_usable)
            return;
        const Uint64 now = ticks_ns();
        if (now >= g_next_user_check)
        {
            g_next_user_check = now + SDL_NS_PER_SECOND;
            check_players(events);
        }
        for (size_t slot = 0; slot < g_players.size(); ++slot)
        {
            Player &player = g_players[slot];
            if (player.handle < 0)
                continue;
            sce::PadData state{};
            const int read = scePadReadState(player.handle, &state);
            if (read != 0 || state.connected == 0)
            {
                if (player.pad == nullptr)
                    continue;
                if (player.silent_since == 0)
                {
                    player.silent_since = now;
                    update(*player.pad, at_rest(), events);
                }
                else if (now - player.silent_since >= pad_grace_ns)
                {
                    std::fprintf(stderr, "[pad] no answer for %.1f s (result 0x%08x, connected %d)\n",
                                 static_cast<double>(now - player.silent_since) / SDL_NS_PER_SECOND, static_cast<unsigned>(read),
                                 static_cast<int>(state.connected));
                    detach(player, events);
                }
                continue;
            }
            if (player.silent_since != 0)
            {
                if (player.pad != nullptr)
                    std::fprintf(stderr, "[pad] answering again after %.2f s\n",
                                 static_cast<double>(now - player.silent_since) / SDL_NS_PER_SECOND);
                player.silent_since = 0;
            }
            if (player.pad == nullptr)
                attach(static_cast<int>(slot), events);
            if ((state.buttons & sce::pad_intercepted) != 0)
                state = at_rest();
            update(*player.pad, state, events);
            if (player.pad->rumble_ends != 0 && now >= player.pad->rumble_ends)
            {
                player.pad->rumble_ends = 0;
                vibrate(*player.pad, {});
            }
        }
    }
    for (SDL_Event &e : events) // outside the lock: an event watch may call back in
        push_event(e);
}

template <typename Id> Id *list(int *count)
{
    std::lock_guard hold(g_lock);
    auto *ids = static_cast<Id *>(SDL_malloc(sizeof(Id) * (g_pads.size() + 1)));
    if (ids == nullptr)
        return nullptr;
    int n = 0;
    for (const auto &p : g_pads)
        if (p->attached)
            ids[n++] = p->id;
    ids[n] = 0;
    if (count != nullptr)
        *count = n;
    return ids;
}

template <typename Handle> Handle *open(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    Pad *p = connected(id);
    if (p == nullptr)
    {
        int count = 0;
        SDL_free(list<SDL_JoystickID>(&count));
        set_error("There are %d joysticks available", count);
        return nullptr;
    }
    ++p->opened;
    return reinterpret_cast<Handle *>(p);
}

void close(Pad *p)
{
    if (p == nullptr || --p->opened > 0)
        return;
    vibrate(*p, {});
    p->rumble_ends = 0;
    forget_if_unused(p);
}

bool no_such_device()
{
    return set_error("Joystick hasn't been opened yet");
}
} // namespace

namespace mkw::sdl
{
void start_gamepads()
{
    {
        std::lock_guard hold(g_lock);
        if (!g_started)
        {
            g_started = true;
            const int service = sceUserServiceInitialize(nullptr);
            const int pads = scePadInit();
            g_usable = (service == 0 || static_cast<uint32_t>(service) == sce::error_user_already_initialized) && pads == 0;
            if (!g_usable)
                std::fprintf(stderr, "[pad] no controllers: user service 0x%08x, pads 0x%08x\n", static_cast<unsigned>(service),
                             static_cast<unsigned>(pads));
        }
    }
    pump(); // SDL finds the pads already there when it starts
    add_pump(pump);
}

void stop_gamepads()
{
    std::lock_guard hold(g_lock);
    for (auto &p : g_pads)
        vibrate(*p, {});
}
} // namespace mkw::sdl

// ---- which pads there are ----
extern "C" SDL_JoystickID *SDL_GetGamepads(int *count)
{
    return list<SDL_JoystickID>(count);
}
extern "C" SDL_JoystickID *SDL_GetJoysticks(int *count)
{
    return list<SDL_JoystickID>(count);
}
extern "C" bool SDL_IsGamepad(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    return connected(id) != nullptr;
}
extern "C" const char *SDL_GetGamepadNameForID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    if (connected(id) != nullptr)
        return pad_name;
    no_such_device();
    return nullptr;
}
extern "C" const char *SDL_GetJoystickNameForID(SDL_JoystickID id)
{
    return SDL_GetGamepadNameForID(id);
}
extern "C" int SDL_GetGamepadPlayerIndexForID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    return player_index_of(id);
}
extern "C" SDL_GUID SDL_GetGamepadGUIDForID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    return connected(id) != nullptr ? pad_guid : SDL_GUID{};
}
extern "C" SDL_GUID SDL_GetJoystickGUIDForID(SDL_JoystickID id)
{
    return SDL_GetGamepadGUIDForID(id);
}
extern "C" Uint16 SDL_GetJoystickVendorForID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    return connected(id) != nullptr ? pad_vendor : 0;
}
extern "C" Uint16 SDL_GetJoystickProductForID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    return connected(id) != nullptr ? pad_product : 0;
}
extern "C" char *SDL_GetGamepadMappingForID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    if (connected(id) == nullptr)
    {
        no_such_device();
        return nullptr;
    }
    char guid[33];
    SDL_GUIDToString(pad_guid, guid, sizeof(guid));
    const std::string mapping = std::string(guid) + "," + pad_name +
                                ",a:b0,b:b1,x:b2,y:b3,start:b6,leftstick:b7,rightstick:b8,leftshoulder:b9,rightshoulder:b10,"
                                "dpup:b11,dpdown:b12,dpleft:b13,dpright:b14,touchpad:b20,leftx:a0,lefty:a1,rightx:a2,righty:a3,"
                                "lefttrigger:a4,righttrigger:a5,";
    return SDL_strdup(mapping.c_str());
}
// The console's pads need no mapping; a well-formed one for some other pad is accepted, as SDL accepts it, and not used.
extern "C" int SDL_AddGamepadMapping(const char *mapping)
{
    if (mapping == nullptr)
    {
        invalid_param("mapping");
        return -1;
    }
    if (std::count(mapping, mapping + std::strlen(mapping), ',') < 2)
    {
        set_error("Couldn't parse mapping");
        return -1;
    }
    return 1;
}

// ---- opening and closing ----
extern "C" SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id)
{
    return open<SDL_Gamepad>(id);
}
extern "C" SDL_Joystick *SDL_OpenJoystick(SDL_JoystickID id)
{
    return open<SDL_Joystick>(id);
}
extern "C" SDL_Gamepad *SDL_GetGamepadFromID(SDL_JoystickID id)
{
    std::lock_guard hold(g_lock);
    Pad *p = find(id);
    return p != nullptr && p->opened > 0 ? reinterpret_cast<SDL_Gamepad *>(p) : nullptr;
}
extern "C" void SDL_CloseGamepad(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    close(from(gamepad));
}
extern "C" void SDL_CloseJoystick(SDL_Joystick *joystick)
{
    std::lock_guard hold(g_lock);
    close(from(joystick));
}

// ---- about one open pad ----
extern "C" SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    return p != nullptr ? p->id : 0;
}
extern "C" SDL_Joystick *SDL_GetGamepadJoystick(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    return reinterpret_cast<SDL_Joystick *>(gamepad_or_error(gamepad));
}
extern "C" SDL_JoystickID SDL_GetJoystickID(SDL_Joystick *joystick)
{
    std::lock_guard hold(g_lock);
    const Pad *p = joystick_or_error(joystick);
    return p != nullptr ? p->id : 0;
}
extern "C" const char *SDL_GetGamepadName(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    return gamepad_or_error(gamepad) != nullptr ? pad_name : nullptr;
}
extern "C" const char *SDL_GetGamepadPath(SDL_Gamepad *gamepad)
{
    static const char *paths[sce::max_users] = {"ps5-pad-0", "ps5-pad-1", "ps5-pad-2", "ps5-pad-3"};
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    return p != nullptr ? paths[p->slot] : nullptr;
}
extern "C" const char *SDL_GetGamepadSerial(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    gamepad_or_error(gamepad);
    return nullptr; // see the top of this file
}
extern "C" SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    return gamepad_or_error(gamepad) != nullptr ? SDL_GAMEPAD_TYPE_PS5 : SDL_GAMEPAD_TYPE_UNKNOWN;
}
extern "C" Uint16 SDL_GetGamepadVendor(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    return gamepad_or_error(gamepad) != nullptr ? pad_vendor : 0;
}
extern "C" Uint16 SDL_GetGamepadProduct(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    return gamepad_or_error(gamepad) != nullptr ? pad_product : 0;
}
extern "C" int SDL_GetGamepadPlayerIndex(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    return p != nullptr ? player_index_of(p->id) : -1;
}
extern "C" bool SDL_SetGamepadPlayerIndex(SDL_Gamepad *gamepad, int player_index)
{
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    if (p == nullptr)
        return false;
    if (p->attached)
        set_player_index(p->id, player_index);
    return true;
}
extern "C" SDL_PropertiesID SDL_GetGamepadProperties(SDL_Gamepad *gamepad)
{
    std::lock_guard hold(g_lock);
    Pad *p = gamepad_or_error(gamepad);
    if (p == nullptr)
        return 0;
    if (p->properties == 0)
    {
        p->properties = SDL_CreateProperties();
        SDL_SetBooleanProperty(p->properties, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, true);
        SDL_SetBooleanProperty(p->properties, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, true);
    }
    return p->properties;
}
// The console shows its pads' batteries itself.
extern "C" SDL_PowerState SDL_GetGamepadPowerInfo(SDL_Gamepad *gamepad, int *percent)
{
    if (percent != nullptr)
        *percent = -1;
    std::lock_guard hold(g_lock);
    return gamepad_or_error(gamepad) != nullptr ? SDL_POWERSTATE_UNKNOWN : SDL_POWERSTATE_ERROR;
}

// ---- its sticks, triggers and buttons ----
extern "C" Sint16 SDL_GetGamepadAxis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis)
{
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    return p != nullptr && axis >= 0 && axis < SDL_GAMEPAD_AXIS_COUNT ? gamepad_axis(p->state, axis) : Sint16{0};
}
extern "C" bool SDL_GetGamepadButton(SDL_Gamepad *gamepad, SDL_GamepadButton button)
{
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    return p != nullptr && pressed(p->state, button);
}
extern "C" int SDL_GetNumJoystickAxes(SDL_Joystick *joystick)
{
    std::lock_guard hold(g_lock);
    return joystick_or_error(joystick) != nullptr ? SDL_GAMEPAD_AXIS_COUNT : -1;
}
extern "C" Sint16 SDL_GetJoystickAxis(SDL_Joystick *joystick, int axis)
{
    std::lock_guard hold(g_lock);
    const Pad *p = joystick_or_error(joystick);
    if (p == nullptr)
        return 0;
    if (axis < 0 || axis >= SDL_GAMEPAD_AXIS_COUNT)
    {
        set_error("Joystick only has %d axes", static_cast<int>(SDL_GAMEPAD_AXIS_COUNT));
        return 0;
    }
    return joystick_axis(p->state, axis);
}

// ---- rumble and light bar ----
extern "C" bool SDL_RumbleGamepad(SDL_Gamepad *gamepad, Uint16 low, Uint16 high, Uint32 duration_ms)
{
    std::lock_guard hold(g_lock);
    Pad *p = gamepad_or_error(gamepad);
    if (p == nullptr)
        return false;
    vibrate(*p, {static_cast<uint8_t>(low >> 8), static_cast<uint8_t>(high >> 8)});
    const bool on = low != 0 || high != 0;
    p->rumble_ends = on && duration_ms != 0 ? ticks_ns() + SDL_MS_TO_NS(static_cast<Uint64>(duration_ms)) : 0;
    return true;
}
extern "C" bool SDL_SetGamepadLED(SDL_Gamepad *gamepad, Uint8 red, Uint8 green, Uint8 blue)
{
    std::lock_guard hold(g_lock);
    Pad *p = gamepad_or_error(gamepad);
    if (p == nullptr)
        return false;
    const sce::PadColor color{red, green, blue, 255};
    if (!p->attached || scePadSetLightBar(p->handle, &color) != 0)
        return set_error("The controller's light did not change");
    return true;
}

// ---- motion ----
// Units: the console gives turning in radians a second, as SDL does, and acceleration in g, where SDL has m/s^2. That both
// also agree on the axes (x right, y up, z towards the player) is still to be seen on the console.
extern "C" bool SDL_GamepadHasSensor(SDL_Gamepad *gamepad, SDL_SensorType type)
{
    std::lock_guard hold(g_lock);
    return gamepad_or_error(gamepad) != nullptr && (type == SDL_SENSOR_GYRO || type == SDL_SENSOR_ACCEL);
}
extern "C" bool SDL_SetGamepadSensorEnabled(SDL_Gamepad *gamepad, SDL_SensorType type, bool enabled)
{
    std::lock_guard hold(g_lock);
    Pad *p = gamepad_or_error(gamepad);
    if (p == nullptr)
        return false;
    if (type != SDL_SENSOR_GYRO && type != SDL_SENSOR_ACCEL)
        return unsupported();
    const bool before = p->gyro || p->accel;
    (type == SDL_SENSOR_GYRO ? p->gyro : p->accel) = enabled;
    if (p->attached && before != (p->gyro || p->accel))
        scePadSetMotionSensorState(p->handle, !before);
    return true;
}
extern "C" bool SDL_GetGamepadSensorData(SDL_Gamepad *gamepad, SDL_SensorType type, float *data, int num_values)
{
    std::lock_guard hold(g_lock);
    const Pad *p = gamepad_or_error(gamepad);
    if (p == nullptr)
        return false;
    if (type != SDL_SENSOR_GYRO && type != SDL_SENSOR_ACCEL)
        return unsupported();
    const bool turning = type == SDL_SENSOR_GYRO, on = turning ? p->gyro : p->accel;
    for (int i = 0; i < std::min(num_values, 3); ++i)
        data[i] = !on ? 0.0f : turning ? p->state.angular_velocity[i] : p->state.acceleration[i] * standard_gravity;
    return true;
}

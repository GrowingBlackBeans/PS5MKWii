/*
 * PS5MKWii SDL shim: gamepads, joysticks, sensors, HID devices and audio.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Not yet: the PS5's pads (libScePad: buttons, sticks, motion, light bar, rumble) and audio (sceAudioOut) are the
 * shim's next step. Until then this answers exactly as SDL does on a machine with no pad and no audio device: empty
 * device lists, an error for anything opened. The parts that need no device are complete: the gamepad axis and
 * button names (SDL_gamepad.c's tables) and GUID decoding (SDL_joystick.c's layout).
 * HID (SDL_hidapi.h) stays empty for good: WiiCompiled uses it for Wii Remotes over Bluetooth, which a PS5 app
 * cannot reach.
 */
#include "sdl_internal.hpp"

using namespace mkw::sdl;

namespace
{
template <typename Id> Id *empty_list(int *count)
{
    auto *ids = static_cast<Id *>(SDL_malloc(sizeof(Id)));
    ids[0] = 0;
    if (count != nullptr)
        *count = 0;
    return ids;
}

bool no_such_device()
{
    return set_error("Joystick hasn't been opened yet");
}

bool null_gamepad()
{
    return invalid_param("gamepad");
}
} // namespace

// ---- names (SDL_gamepad.c) ----
extern "C" const char *SDL_GetGamepadStringForAxis(SDL_GamepadAxis axis)
{
    static const char *names[] = {"leftx", "lefty", "rightx", "righty", "lefttrigger", "righttrigger"};
    static_assert(sizeof(names) / sizeof(names[0]) == SDL_GAMEPAD_AXIS_COUNT);
    return axis > SDL_GAMEPAD_AXIS_INVALID && axis < SDL_GAMEPAD_AXIS_COUNT ? names[axis] : nullptr;
}

extern "C" const char *SDL_GetGamepadStringForButton(SDL_GamepadButton button)
{
    static const char *names[] = {"a",       "b",          "x",            "y",           "back",
                                  "guide",   "start",      "leftstick",    "rightstick",  "leftshoulder",
                                  "rightshoulder", "dpup", "dpdown",       "dpleft",      "dpright",
                                  "misc1",   "paddle1",    "paddle2",      "paddle3",     "paddle4",
                                  "touchpad", "misc2",     "misc3",        "misc4",       "misc5",
                                  "misc6"};
    static_assert(sizeof(names) / sizeof(names[0]) == SDL_GAMEPAD_BUTTON_COUNT);
    return button > SDL_GAMEPAD_BUTTON_INVALID && button < SDL_GAMEPAD_BUTTON_COUNT ? names[button] : nullptr;
}

// ---- GUIDs (SDL_joystick.c's layout) ----
extern "C" void SDL_GetJoystickGUIDInfo(SDL_GUID guid, Uint16 *vendor, Uint16 *product, Uint16 *version, Uint16 *crc16)
{
    Uint16 g[8];
    SDL_memcpy(g, guid.data, sizeof(g)); // little-endian 16-bit words, as SDL_Swap16LE reads them
    const Uint16 bus = g[0];
    constexpr Uint16 bus_virtual = 0xFF; // SDL_HARDWARE_BUS_VIRTUAL
    Uint16 v = 0, p = 0, ver = 0, crc = 0;
    if ((bus < ' ' || bus == bus_virtual) && g[3] == 0 && g[5] == 0)
    {
        // bus, CRC16 of the name, vendor, 0, product, 0, version, driver and type
        v = g[2];
        p = g[4];
        ver = g[6];
        crc = g[1];
    }
    else if (bus < ' ' || bus == bus_virtual)
        crc = g[1]; // bus, CRC16, then part of the name: no vendor or product
    if (vendor != nullptr)
        *vendor = v;
    if (product != nullptr)
        *product = p;
    if (version != nullptr)
        *version = ver;
    if (crc16 != nullptr)
        *crc16 = crc;
}

// ---- gamepads and joysticks: no device yet ----
extern "C" SDL_JoystickID *SDL_GetGamepads(int *count)
{
    return empty_list<SDL_JoystickID>(count);
}
extern "C" SDL_JoystickID *SDL_GetJoysticks(int *count)
{
    return empty_list<SDL_JoystickID>(count);
}
extern "C" bool SDL_IsGamepad(SDL_JoystickID instance_id)
{
    (void)instance_id;
    return false;
}
extern "C" SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID instance_id)
{
    (void)instance_id;
    set_error("There are %d joysticks available", 0);
    return nullptr;
}
extern "C" SDL_Joystick *SDL_OpenJoystick(SDL_JoystickID instance_id)
{
    (void)instance_id;
    set_error("There are %d joysticks available", 0);
    return nullptr;
}
extern "C" SDL_Gamepad *SDL_GetGamepadFromID(SDL_JoystickID instance_id)
{
    (void)instance_id;
    return nullptr;
}
extern "C" void SDL_CloseGamepad(SDL_Gamepad *gamepad)
{
    (void)gamepad;
}
extern "C" void SDL_CloseJoystick(SDL_Joystick *joystick)
{
    (void)joystick;
}
// SDL keeps added mappings for pads that may connect later; with no pads yet, a well-formed mapping is accepted.
extern "C" int SDL_AddGamepadMapping(const char *mapping)
{
    if (mapping == nullptr)
    {
        invalid_param("mapping");
        return -1;
    }
    int commas = 0;
    for (const char *c = mapping; *c; ++c)
        commas += *c == ',';
    if (commas < 2)
    {
        set_error("Couldn't parse mapping");
        return -1;
    }
    return 1;
}

// Calls about one device: an ID or a handle that cannot exist yet.
extern "C" const char *SDL_GetGamepadNameForID(SDL_JoystickID id)
{
    (void)id;
    no_such_device();
    return nullptr;
}
extern "C" const char *SDL_GetJoystickNameForID(SDL_JoystickID id)
{
    (void)id;
    no_such_device();
    return nullptr;
}
extern "C" int SDL_GetGamepadPlayerIndexForID(SDL_JoystickID id)
{
    (void)id;
    return -1;
}
extern "C" SDL_GUID SDL_GetGamepadGUIDForID(SDL_JoystickID id)
{
    (void)id;
    return SDL_GUID{};
}
extern "C" SDL_GUID SDL_GetJoystickGUIDForID(SDL_JoystickID id)
{
    (void)id;
    return SDL_GUID{};
}
extern "C" char *SDL_GetGamepadMappingForID(SDL_JoystickID id)
{
    (void)id;
    no_such_device();
    return nullptr;
}
extern "C" Uint16 SDL_GetJoystickVendorForID(SDL_JoystickID id)
{
    (void)id;
    return 0;
}
extern "C" Uint16 SDL_GetJoystickProductForID(SDL_JoystickID id)
{
    (void)id;
    return 0;
}
extern "C" SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return 0;
}
extern "C" SDL_Joystick *SDL_GetGamepadJoystick(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return nullptr;
}
extern "C" SDL_JoystickID SDL_GetJoystickID(SDL_Joystick *joystick)
{
    (void)joystick;
    invalid_param("joystick");
    return 0;
}
extern "C" const char *SDL_GetGamepadName(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return nullptr;
}
extern "C" const char *SDL_GetGamepadPath(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return nullptr;
}
extern "C" const char *SDL_GetGamepadSerial(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return nullptr;
}
extern "C" SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return SDL_GAMEPAD_TYPE_UNKNOWN;
}
extern "C" Uint16 SDL_GetGamepadVendor(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return 0;
}
extern "C" Uint16 SDL_GetGamepadProduct(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return 0;
}
extern "C" int SDL_GetGamepadPlayerIndex(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return -1;
}
extern "C" bool SDL_SetGamepadPlayerIndex(SDL_Gamepad *gamepad, int player_index)
{
    (void)gamepad, (void)player_index;
    return null_gamepad();
}
extern "C" SDL_PropertiesID SDL_GetGamepadProperties(SDL_Gamepad *gamepad)
{
    (void)gamepad;
    null_gamepad();
    return 0;
}
extern "C" SDL_PowerState SDL_GetGamepadPowerInfo(SDL_Gamepad *gamepad, int *percent)
{
    (void)gamepad;
    if (percent != nullptr)
        *percent = -1;
    null_gamepad();
    return SDL_POWERSTATE_ERROR;
}
extern "C" Sint16 SDL_GetGamepadAxis(SDL_Gamepad *gamepad, SDL_GamepadAxis axis)
{
    (void)gamepad, (void)axis;
    null_gamepad();
    return 0;
}
extern "C" bool SDL_GetGamepadButton(SDL_Gamepad *gamepad, SDL_GamepadButton button)
{
    (void)gamepad, (void)button;
    null_gamepad();
    return false;
}
extern "C" Sint16 SDL_GetJoystickAxis(SDL_Joystick *joystick, int axis)
{
    (void)joystick, (void)axis;
    invalid_param("joystick");
    return 0;
}
extern "C" int SDL_GetNumJoystickAxes(SDL_Joystick *joystick)
{
    (void)joystick;
    invalid_param("joystick");
    return -1;
}
extern "C" bool SDL_RumbleGamepad(SDL_Gamepad *gamepad, Uint16 low, Uint16 high, Uint32 duration_ms)
{
    (void)gamepad, (void)low, (void)high, (void)duration_ms;
    return null_gamepad();
}
extern "C" bool SDL_SetGamepadLED(SDL_Gamepad *gamepad, Uint8 red, Uint8 green, Uint8 blue)
{
    (void)gamepad, (void)red, (void)green, (void)blue;
    return null_gamepad();
}
extern "C" bool SDL_GamepadHasSensor(SDL_Gamepad *gamepad, SDL_SensorType type)
{
    (void)gamepad, (void)type;
    null_gamepad();
    return false;
}
extern "C" bool SDL_SetGamepadSensorEnabled(SDL_Gamepad *gamepad, SDL_SensorType type, bool enabled)
{
    (void)gamepad, (void)type, (void)enabled;
    return null_gamepad();
}
extern "C" bool SDL_GetGamepadSensorData(SDL_Gamepad *gamepad, SDL_SensorType type, float *data, int num_values)
{
    (void)gamepad, (void)type, (void)data, (void)num_values;
    return null_gamepad();
}

// ---- sensors (standalone ones; a pad's motion comes through its gamepad) ----
extern "C" SDL_SensorID *SDL_GetSensors(int *count)
{
    return empty_list<SDL_SensorID>(count);
}
extern "C" SDL_SensorType SDL_GetSensorTypeForID(SDL_SensorID instance_id)
{
    (void)instance_id;
    return SDL_SENSOR_INVALID;
}
extern "C" SDL_Sensor *SDL_OpenSensor(SDL_SensorID instance_id)
{
    (void)instance_id;
    set_error("Sensor %" SDL_PRIu32 " hasn't been opened yet", instance_id);
    return nullptr;
}
extern "C" void SDL_CloseSensor(SDL_Sensor *sensor)
{
    (void)sensor;
}
extern "C" bool SDL_GetSensorData(SDL_Sensor *sensor, float *data, int num_values)
{
    (void)sensor, (void)data, (void)num_values;
    return invalid_param("sensor");
}
extern "C" void SDL_UpdateSensors(void)
{
}

// ---- HID: no Bluetooth or USB HID access for a PS5 app ----
extern "C" int SDL_hid_init(void)
{
    return 0; // initialised, with nothing to find
}
extern "C" Uint32 SDL_hid_device_change_count(void)
{
    return 0;
}
extern "C" SDL_hid_device_info *SDL_hid_enumerate(unsigned short vendor_id, unsigned short product_id)
{
    (void)vendor_id, (void)product_id;
    return nullptr;
}
extern "C" void SDL_hid_free_enumeration(SDL_hid_device_info *devs)
{
    (void)devs;
}
extern "C" SDL_hid_device *SDL_hid_open_path(const char *path)
{
    (void)path;
    unsupported();
    return nullptr;
}
extern "C" int SDL_hid_close(SDL_hid_device *dev)
{
    (void)dev;
    return -1;
}
extern "C" int SDL_hid_read_timeout(SDL_hid_device *dev, unsigned char *data, size_t length, int milliseconds)
{
    (void)dev, (void)data, (void)length, (void)milliseconds;
    return -1;
}
extern "C" int SDL_hid_write(SDL_hid_device *dev, const unsigned char *data, size_t length)
{
    (void)dev, (void)data, (void)length;
    return -1;
}

// ---- audio: no device yet ----
extern "C" SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID devid, const SDL_AudioSpec *spec,
                                                      SDL_AudioStreamCallback callback, void *userdata)
{
    (void)devid, (void)spec, (void)callback, (void)userdata;
    set_error("No audio device yet: PS5MKWii's audio output (sceAudioOut) is not yet written");
    return nullptr;
}
extern "C" void SDL_DestroyAudioStream(SDL_AudioStream *stream)
{
    (void)stream;
}
extern "C" bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len)
{
    (void)stream, (void)buf, (void)len;
    return invalid_param("stream");
}
extern "C" int SDL_GetAudioStreamQueued(SDL_AudioStream *stream)
{
    (void)stream;
    invalid_param("stream");
    return -1;
}
extern "C" bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream)
{
    (void)stream;
    return invalid_param("stream");
}
extern "C" bool SDL_SetAudioStreamGain(SDL_AudioStream *stream, float gain)
{
    (void)stream, (void)gain;
    return invalid_param("stream");
}

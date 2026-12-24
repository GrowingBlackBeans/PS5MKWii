/*
 * PS5MKWii SDL shim: gamepad names, GUIDs, standalone sensors and HID devices: the input calls that need no device.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The pads themselves are in sdl_gamepad.cpp. The axis and button names are SDL_gamepad.c's tables, GUID decoding is
 * SDL_joystick.c's layout. HID (SDL_hidapi.h) stays empty for good: WiiCompiled uses it for Wii Remotes over Bluetooth,
 * which a PS5 app cannot reach.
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

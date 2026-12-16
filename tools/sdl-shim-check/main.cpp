// Behaviour check for the PS5 SDL shim (ps5/sdl). Built twice by scripts/sdl_shim_check.sh, against real SDL 3.4.10
// and against the shim; both print one line per check and the outputs must match. It covers what the shim does
// without a device: errors, properties, hints, environment, GUIDs, gamepad names, streams, folders, events, time,
// pixel formats, surfaces, threads, and the empty device lists. Paths are printed relative to a scratch folder.
#include <SDL3/SDL.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

static void line(const char *label, const std::string &value)
{
    std::printf("%-44s %s\n", label, value.c_str());
}
static std::string b(bool v)
{
    return v ? "true" : "false";
}
static std::string n(long long v)
{
    return std::to_string(v);
}
static std::string s(const char *v)
{
    return v != nullptr ? std::string("\"") + v + "\"" : "null";
}
static std::string err()
{
    return s(SDL_GetError());
}

static int g_watch_calls = 0;
static bool SDLCALL watch(void *userdata, SDL_Event *event)
{
    (void)userdata;
    if (event->type >= SDL_EVENT_USER)
        ++g_watch_calls;
    return true;
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    const std::string dir = argv[1]; // a fresh scratch folder, made by the script

    // errors
    line("error at start", err());
    line("SetError returns", b(SDL_SetError("code %d", 5)));
    line("error after SetError", err());

    // properties
    const SDL_PropertiesID p = SDL_CreateProperties();
    line("CreateProperties nonzero", b(p != 0));
    line("SetNumberProperty", b(SDL_SetNumberProperty(p, "n", 42)));
    line("SetFloatProperty", b(SDL_SetFloatProperty(p, "f", 1.5f)));
    line("SetBooleanProperty", b(SDL_SetBooleanProperty(p, "b", true)));
    line("SetStringProperty", b(SDL_SetStringProperty(p, "s", "hello")));
    line("SetStringProperty false-ish", b(SDL_SetStringProperty(p, "s0", "FALSE")));
    int marker = 0;
    line("SetPointerProperty", b(SDL_SetPointerProperty(p, "p", &marker)));
    line("GetPointerProperty", b(SDL_GetPointerProperty(p, "p", nullptr) == &marker));
    line("GetNumberProperty n", n(SDL_GetNumberProperty(p, "n", -1)));
    line("GetNumberProperty f", n(SDL_GetNumberProperty(p, "f", -1)));
    line("GetNumberProperty b", n(SDL_GetNumberProperty(p, "b", -1)));
    line("GetNumberProperty missing", n(SDL_GetNumberProperty(p, "x", -1)));
    line("GetFloatProperty n", n(static_cast<long long>(SDL_GetFloatProperty(p, "n", -1) * 10)));
    line("GetBooleanProperty n", b(SDL_GetBooleanProperty(p, "n", false)));
    line("GetBooleanProperty s", b(SDL_GetBooleanProperty(p, "s", false)));
    line("GetBooleanProperty s0", b(SDL_GetBooleanProperty(p, "s0", true)));
    line("GetBooleanProperty missing", b(SDL_GetBooleanProperty(p, "x", true)));
    line("GetStringProperty s", s(SDL_GetStringProperty(p, "s", "d")));
    line("GetStringProperty n", s(SDL_GetStringProperty(p, "n", "d")));
    line("GetStringProperty b", s(SDL_GetStringProperty(p, "b", "d")));
    line("GetStringProperty missing", s(SDL_GetStringProperty(p, "x", "d")));
    line("SetPointerProperty null clears", b(SDL_SetPointerProperty(p, "p", nullptr)));
    line("HasProperty after clear", b(SDL_HasProperty(p, "p")));
    line("SetStringProperty null clears", b(SDL_SetStringProperty(p, "s", nullptr)));
    line("HasProperty s after clear", b(SDL_HasProperty(p, "s")));
    line("SetNumberProperty on 0", b(SDL_SetNumberProperty(0, "n", 1)));
    SDL_DestroyProperties(p);
    line("GetNumberProperty destroyed", n(SDL_GetNumberProperty(p, "n", -7)));

    // hints
    line("GetHint unset", s(SDL_GetHint("PS5MKWII_TEST_HINT")));
    line("SetHint", b(SDL_SetHint("PS5MKWII_TEST_HINT", "1")));
    line("GetHint set", s(SDL_GetHint("PS5MKWII_TEST_HINT")));
    setenv("PS5MKWII_TEST_ENV", "env", 1); // after SDL's snapshot of the environment: SDL does not see it
    line("SetHint under env", b(SDL_SetHint("PS5MKWII_TEST_ENV", "hint")));
    line("GetHint under env", s(SDL_GetHint("PS5MKWII_TEST_ENV")));
    line("SetHintWithPriority override", b(SDL_SetHintWithPriority("PS5MKWII_TEST_ENV", "over", SDL_HINT_OVERRIDE)));
    line("GetHint override", s(SDL_GetHint("PS5MKWII_TEST_ENV")));
    line("SetHint lower than override", b(SDL_SetHintWithPriority("PS5MKWII_TEST_ENV", "low", SDL_HINT_NORMAL)));
    // set before the program started (the script passes it): the environment wins over a normal hint
    line("GetHint from startup env", s(SDL_GetHint("PS5MKWII_TEST_PREENV")));
    line("SetHint under startup env", b(SDL_SetHint("PS5MKWII_TEST_PREENV", "hint")) + " " + err());
    line("GetHint under startup env", s(SDL_GetHint("PS5MKWII_TEST_PREENV")));
    line("SetHint over startup env", b(SDL_SetHintWithPriority("PS5MKWII_TEST_PREENV", "o", SDL_HINT_OVERRIDE)));
    line("GetHint over startup env", s(SDL_GetHint("PS5MKWII_TEST_PREENV")));
    line("SetHint null", b(SDL_SetHint("PS5MKWII_TEST_HINT", nullptr)));
    line("GetHint after null", s(SDL_GetHint("PS5MKWII_TEST_HINT")));

    // environment and strings
    SDL_Environment *env = SDL_CreateEnvironment(false);
    line("CreateEnvironment", b(env != nullptr));
    line("UnsetEnvironmentVariable", b(SDL_UnsetEnvironmentVariable(env, "PATH")));
    line("UnsetEnvironmentVariable bad name", b(SDL_UnsetEnvironmentVariable(env, "A=B")));
    SDL_DestroyEnvironment(env);
    char *dup = SDL_strdup("copy");
    line("strdup", s(dup));
    SDL_free(dup);
    line("strstr", s(SDL_strstr("haystack", "st")));
    line("strstr missing", s(SDL_strstr("haystack", "zz")));

    // GUIDs
    const SDL_GUID g = SDL_StringToGUID("030000005e0400008e02000014010000");
    char text[33];
    SDL_GUIDToString(g, text, sizeof(text));
    line("GUID round trip", s(text));
    char small[8];
    SDL_GUIDToString(g, small, sizeof(small));
    line("GUIDToString small buffer", s(small));
    SDL_GUIDToString(SDL_StringToGUID("0Xg3a"), text, sizeof(text));
    line("StringToGUID odd and invalid", s(text));
    const char *guids[] = {"030000005e0400008e02000014010000", "05000000ff0000002a00000000000000",
                           "0300abcd4a6f797374696b0000000000", "4c6f6e67206e616d65206865726521"};
    for (const char *gs : guids)
    {
        Uint16 v = 1, pr = 1, ver = 1, crc = 1;
        SDL_GetJoystickGUIDInfo(SDL_StringToGUID(gs), &v, &pr, &ver, &crc);
        char out[96];
        std::snprintf(out, sizeof(out), "vendor %04x product %04x version %04x crc %04x", v, pr, ver, crc);
        line((std::string("GUIDInfo ") + gs).c_str(), out);
    }

    // gamepad names
    for (int a = -1; a <= SDL_GAMEPAD_AXIS_COUNT; ++a)
        line(("axis name " + n(a)).c_str(), s(SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(a))));
    for (int k = -1; k <= SDL_GAMEPAD_BUTTON_COUNT; ++k)
        line(("button name " + n(k)).c_str(), s(SDL_GetGamepadStringForButton(static_cast<SDL_GamepadButton>(k))));

    // streams
    const std::string file = dir + "/stream.bin";
    SDL_IOStream *io = SDL_IOFromFile(file.c_str(), "wb");
    line("IOFromFile wb", b(io != nullptr));
    line("WriteU8", b(SDL_WriteU8(io, 0x11)));
    line("WriteU16LE", b(SDL_WriteU16LE(io, 0x2233)));
    line("WriteU32LE", b(SDL_WriteU32LE(io, 0x44556677)));
    line("WriteS32LE", b(SDL_WriteS32LE(io, -2)));
    line("WriteIO", n(static_cast<long long>(SDL_WriteIO(io, "abc", 3))));
    line("FlushIO", b(SDL_FlushIO(io)));
    line("TellIO after writes", n(SDL_TellIO(io)));
    line("CloseIO", b(SDL_CloseIO(io)));
    io = SDL_IOFromFile(file.c_str(), "rb");
    line("GetIOSize", n(SDL_GetIOSize(io)));
    line("TellIO after size", n(SDL_TellIO(io)));
    Uint8 u8 = 0;
    Uint16 u16 = 0;
    Uint32 u32 = 0;
    line("ReadU8", b(SDL_ReadU8(io, &u8)) + " " + n(u8));
    line("ReadU16LE", b(SDL_ReadU16LE(io, &u16)) + " " + n(u16));
    line("ReadU32LE", b(SDL_ReadU32LE(io, &u32)) + " " + n(u32));
    line("status after reads", n(SDL_GetIOStatus(io)));
    line("ReadIO zero bytes", n(static_cast<long long>(SDL_ReadIO(io, &u32, 0))));
    line("SeekIO end-2", n(SDL_SeekIO(io, -2, SDL_IO_SEEK_END)));
    char rest[8] = {};
    line("ReadIO past end", n(static_cast<long long>(SDL_ReadIO(io, rest, sizeof(rest)))) + " " + s(rest));
    line("status at end", n(SDL_GetIOStatus(io)));
    line("ReadU32LE at end", b(SDL_ReadU32LE(io, &u32)));
    line("SeekIO set 1", n(SDL_SeekIO(io, 1, SDL_IO_SEEK_SET)));
    line("SeekIO bad whence", n(SDL_SeekIO(io, 0, static_cast<SDL_IOWhence>(9))));
    line("CloseIO read", b(SDL_CloseIO(io)));
    line("CloseIO null", b(SDL_CloseIO(nullptr)));
    line("IOFromFile missing", b(SDL_IOFromFile((dir + "/none/x").c_str(), "rb") != nullptr));

    // folders
    line("CreateDirectory nested/", b(SDL_CreateDirectory((dir + "/a/b/c/").c_str())));
    line("CreateDirectory again", b(SDL_CreateDirectory((dir + "/a/b/c").c_str())));
    line("CreateDirectory over a file", b(SDL_CreateDirectory(file.c_str())));
    line("RenamePath", b(SDL_RenamePath((dir + "/a/b/c").c_str(), (dir + "/a/b/d").c_str())));
    line("RenamePath missing", b(SDL_RenamePath((dir + "/zz").c_str(), (dir + "/zy").c_str())));
    line("RemovePath non-empty", b(SDL_RemovePath((dir + "/a").c_str())));
    line("RemovePath empty dir", b(SDL_RemovePath((dir + "/a/b/d").c_str())));
    line("RemovePath missing", b(SDL_RemovePath((dir + "/a/b/d").c_str())));
    const char *base = SDL_GetBasePath();
    line("GetBasePath ends with /", b(base != nullptr && base[std::strlen(base) - 1] == '/'));

    // events
    line("Init events", b(SDL_Init(SDL_INIT_EVENTS)));
    line("RegisterEvents 0", n(SDL_RegisterEvents(0)));
    const Uint32 user = SDL_RegisterEvents(3);
    line("RegisterEvents 3", n(user));
    line("RegisterEvents 2 more", n(SDL_RegisterEvents(2)));
    line("AddEventWatch", b(SDL_AddEventWatch(watch, nullptr)));
    SDL_Event e{};
    while (SDL_PollEvent(&e)) // drop what init queued, if anything
    {
    }
    e = {};
    e.type = user;
    e.user.code = 7;
    line("PushEvent", b(SDL_PushEvent(&e)));
    line("watch calls", n(g_watch_calls));
    line("PollEvent null", b(SDL_PollEvent(nullptr)));
    SDL_Event got{};
    line("PollEvent", b(SDL_PollEvent(&got)));
    line("event type and code", n(got.type - user) + " " + n(got.user.code));
    line("event timestamp set", b(got.common.timestamp != 0));
    line("PollEvent empty", b(SDL_PollEvent(&got)));
    line("GetWindowFromEvent user", b(SDL_GetWindowFromEvent(&e) != nullptr));
    SDL_RemoveEventWatch(watch, nullptr);
    SDL_PushEvent(&e);
    line("watch calls after remove", n(g_watch_calls));
    line("WaitEvent gets it", b(SDL_WaitEvent(&got)));

    // time, threads
    line("GetPerformanceFrequency", n(static_cast<long long>(SDL_GetPerformanceFrequency())));
    const Uint64 t0 = SDL_GetTicksNS();
    SDL_Delay(2);
    line("Delay 2 ms took at least 2 ms", b(SDL_GetTicksNS() - t0 >= 2000000));
    line("IsMainThread", b(SDL_IsMainThread()));
    bool other = true;
    std::thread([&other] { other = SDL_IsMainThread(); }).join();
    line("IsMainThread other thread", b(other));
    line("SetCurrentThreadPriority normal", b(SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_NORMAL)));

    // init, platform, counters, random numbers, log, preferences folder
    line("InitSubSystem joystick", b(SDL_InitSubSystem(SDL_INIT_JOYSTICK)));
    SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
    line("QuitSubSystem joystick done", "true");
    line("GetPlatform", s(SDL_GetPlatform()));
    const Uint64 c0 = SDL_GetPerformanceCounter();
    SDL_Delay(1);
    line("GetPerformanceCounter rises", b(SDL_GetPerformanceCounter() > c0));
    Uint32 bits = 0;
    for (int i = 0; i < 8; ++i)
        bits |= SDL_rand_bits();
    line("rand_bits gives bits", b(bits != 0));
    std::fflush(stdout);
    SDL_Log("log line %d", 3); // goes to the output too (stderr is merged)
    std::fflush(stderr);
    char *pref = SDL_GetPrefPath("org", "app");
    const char *home = std::getenv("HOME");
    const std::string pref_rel = pref != nullptr && home != nullptr ? std::string(pref).substr(std::strlen(home)) : "";
    line("GetPrefPath under HOME", s(pref_rel.c_str()));
    SDL_free(pref);

    // pixel formats and surfaces
    line("format ARGB8888", n(SDL_GetPixelFormatForMasks(32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)));
    line("format ABGR8888", n(SDL_GetPixelFormatForMasks(32, 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000)));
    line("format RGBA8888", n(SDL_GetPixelFormatForMasks(32, 0xFF000000, 0x00FF0000, 0x0000FF00, 0x000000FF)));
    line("format XRGB8888", n(SDL_GetPixelFormatForMasks(32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0)));
    line("format RGB565", n(SDL_GetPixelFormatForMasks(16, 0xF800, 0x07E0, 0x001F, 0)));
    line("format unknown", n(SDL_GetPixelFormatForMasks(32, 1, 2, 4, 8)));
    Uint32 pixels[4] = {};
    SDL_Surface *surface = SDL_CreateSurfaceFrom(2, 2, SDL_PIXELFORMAT_ARGB8888, pixels, 8);
    line("CreateSurfaceFrom", b(surface != nullptr) + " " + n(surface->w) + "x" + n(surface->h) + " pitch " + n(surface->pitch) +
                                  " pixels " + b(surface->pixels == pixels));
    SDL_DestroySurface(surface);
    line("CreateSurfaceFrom negative", b(SDL_CreateSurfaceFrom(-1, 2, SDL_PIXELFORMAT_ARGB8888, pixels, 8) != nullptr));

    // device lists with no device
    line("Init gamepad", b(SDL_Init(SDL_INIT_GAMEPAD)));
    int count = -1;
    SDL_JoystickID *pads = SDL_GetGamepads(&count);
    line("GetGamepads", b(pads != nullptr) + " count " + n(count) + " end " + n(pads != nullptr ? pads[0] : -1));
    SDL_free(pads);
    line("OpenGamepad 5", b(SDL_OpenGamepad(5) != nullptr));
    line("IsGamepad 5", b(SDL_IsGamepad(5)));
    line("GetGamepadName null", s(SDL_GetGamepadName(nullptr)));
    line("RumbleGamepad null", b(SDL_RumbleGamepad(nullptr, 1, 1, 10)));
    line("GetGamepadButton null", b(SDL_GetGamepadButton(nullptr, SDL_GAMEPAD_BUTTON_SOUTH)));
    count = -1;
    SDL_SensorID *sensors = SDL_GetSensors(&count);
    line("GetSensors", b(sensors != nullptr) + " count " + n(count));
    SDL_free(sensors);
    SDL_Quit();
    return 0;
}

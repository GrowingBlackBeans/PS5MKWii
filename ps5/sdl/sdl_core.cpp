/*
 * PS5MKWii SDL shim: errors, hints, properties, environment, strings, log, init, time, GUIDs, pixel formats,
 * surfaces, clipboard, processes and URLs.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "sdl_internal.hpp"

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <thread>
#include <unistd.h>

extern char **environ;

namespace
{
thread_local std::string g_error; // SDL keeps one error message per thread

// The thread that ran static initialisation is the program's main thread.
const std::thread::id g_main_thread = std::this_thread::get_id();
} // namespace

namespace mkw::sdl
{
bool set_error(const char *fmt, ...)
{
    if (fmt == nullptr)
        return false;
    char buffer[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    g_error = buffer;
    return false;
}

bool invalid_param(const char *name)
{
    return set_error("Parameter '%s' is invalid", name);
}

bool unsupported()
{
    return set_error("That operation is not supported");
}

void clear_error()
{
    g_error.clear();
}

// SDL counts ticks from its initialisation; the shim counts from program start, so even the first event of a run
// gets a non-zero time stamp, as with SDL.
namespace
{
const Uint64 g_start_counter = SDL_GetPerformanceCounter();
} // namespace

Uint64 ticks_ns()
{
    const Uint64 now = SDL_GetPerformanceCounter() - g_start_counter; // the counter counts nanoseconds
    return now != 0 ? now : 1;
}
} // namespace mkw::sdl

using namespace mkw::sdl;

// ---- errors ----
extern "C" bool SDL_SetError(SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    if (fmt == nullptr)
        return false;
    char buffer[1024];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    g_error = buffer;
    return false;
}

extern "C" const char *SDL_GetError(void)
{
    return g_error.c_str(); // "" when there is none, as SDL
}

extern "C" bool SDL_ClearError(void)
{
    g_error.clear();
    return true;
}

// ---- properties ----
namespace
{
struct Property
{
    SDL_PropertyType type = SDL_PROPERTY_TYPE_INVALID;
    void *pointer = nullptr;
    std::string string;
    Sint64 number = 0;
    float floating = 0.0f;
    bool boolean = false;
};
std::mutex g_props_lock;
std::map<SDL_PropertiesID, std::map<std::string, Property>> g_props;
SDL_PropertiesID g_next_props = 1;

bool set_property(SDL_PropertiesID props, const char *name, const Property &value)
{
    if (props == 0)
        return invalid_param("props");
    if (name == nullptr || *name == '\0')
        return invalid_param("name");
    std::lock_guard lock(g_props_lock);
    auto group = g_props.find(props);
    if (group == g_props.end())
        return invalid_param("props");
    if (value.type == SDL_PROPERTY_TYPE_INVALID)
        group->second.erase(name); // a null pointer or string clears the property
    else
        group->second[name] = value;
    return true;
}

// A copy of the property, so no lock is held while the caller looks at it.
bool find_property(SDL_PropertiesID props, const char *name, Property &out)
{
    if (props == 0 || name == nullptr)
        return false;
    std::lock_guard lock(g_props_lock);
    auto group = g_props.find(props);
    if (group == g_props.end())
        return false;
    auto it = group->second.find(name);
    if (it == group->second.end())
        return false;
    out = it->second;
    return true;
}
} // namespace

extern "C" SDL_PropertiesID SDL_CreateProperties(void)
{
    std::lock_guard lock(g_props_lock);
    const SDL_PropertiesID id = g_next_props++;
    g_props[id];
    return id;
}

extern "C" void SDL_DestroyProperties(SDL_PropertiesID props)
{
    std::lock_guard lock(g_props_lock);
    g_props.erase(props);
}

extern "C" bool SDL_SetPointerProperty(SDL_PropertiesID props, const char *name, void *value)
{
    Property p;
    if (value != nullptr)
    {
        p.type = SDL_PROPERTY_TYPE_POINTER;
        p.pointer = value;
    }
    return set_property(props, name, p);
}

extern "C" bool SDL_SetStringProperty(SDL_PropertiesID props, const char *name, const char *value)
{
    Property p;
    if (value != nullptr)
    {
        p.type = SDL_PROPERTY_TYPE_STRING;
        p.string = value;
    }
    return set_property(props, name, p);
}

extern "C" bool SDL_SetNumberProperty(SDL_PropertiesID props, const char *name, Sint64 value)
{
    Property p;
    p.type = SDL_PROPERTY_TYPE_NUMBER;
    p.number = value;
    return set_property(props, name, p);
}

extern "C" bool SDL_SetFloatProperty(SDL_PropertiesID props, const char *name, float value)
{
    Property p;
    p.type = SDL_PROPERTY_TYPE_FLOAT;
    p.floating = value;
    return set_property(props, name, p);
}

extern "C" bool SDL_SetBooleanProperty(SDL_PropertiesID props, const char *name, bool value)
{
    Property p;
    p.type = SDL_PROPERTY_TYPE_BOOLEAN;
    p.boolean = value;
    return set_property(props, name, p);
}

extern "C" bool SDL_HasProperty(SDL_PropertiesID props, const char *name)
{
    Property p;
    return find_property(props, name, p);
}

extern "C" SDL_PropertyType SDL_GetPropertyType(SDL_PropertiesID props, const char *name)
{
    Property p;
    return find_property(props, name, p) ? p.type : SDL_PROPERTY_TYPE_INVALID;
}

extern "C" void *SDL_GetPointerProperty(SDL_PropertiesID props, const char *name, void *default_value)
{
    Property p;
    return find_property(props, name, p) && p.type == SDL_PROPERTY_TYPE_POINTER ? p.pointer : default_value;
}

// SDL converts between the scalar types the same way.
extern "C" Sint64 SDL_GetNumberProperty(SDL_PropertiesID props, const char *name, Sint64 default_value)
{
    Property p;
    if (!find_property(props, name, p))
        return default_value;
    switch (p.type)
    {
    case SDL_PROPERTY_TYPE_NUMBER:
        return p.number;
    case SDL_PROPERTY_TYPE_FLOAT:
        return static_cast<Sint64>(std::llround(static_cast<double>(p.floating))); // SDL_round
    case SDL_PROPERTY_TYPE_BOOLEAN:
        return p.boolean ? 1 : 0;
    case SDL_PROPERTY_TYPE_STRING:
        return static_cast<Sint64>(std::strtoll(p.string.c_str(), nullptr, 0));
    default:
        return default_value;
    }
}

extern "C" float SDL_GetFloatProperty(SDL_PropertiesID props, const char *name, float default_value)
{
    Property p;
    if (!find_property(props, name, p))
        return default_value;
    switch (p.type)
    {
    case SDL_PROPERTY_TYPE_FLOAT:
        return p.floating;
    case SDL_PROPERTY_TYPE_NUMBER:
        return static_cast<float>(p.number);
    case SDL_PROPERTY_TYPE_BOOLEAN:
        return p.boolean ? 1.0f : 0.0f;
    case SDL_PROPERTY_TYPE_STRING:
        return std::strtof(p.string.c_str(), nullptr);
    default:
        return default_value;
    }
}

extern "C" bool SDL_GetBooleanProperty(SDL_PropertiesID props, const char *name, bool default_value)
{
    Property p;
    if (!find_property(props, name, p))
        return default_value;
    switch (p.type)
    {
    case SDL_PROPERTY_TYPE_BOOLEAN:
        return p.boolean;
    case SDL_PROPERTY_TYPE_NUMBER:
        return p.number != 0;
    case SDL_PROPERTY_TYPE_FLOAT:
        return p.floating != 0.0f;
    case SDL_PROPERTY_TYPE_STRING:
        // SDL_GetStringBoolean: "0" and "false" (any case) are false, anything else true
        return !(p.string == "0" || SDL_strcasecmp(p.string.c_str(), "false") == 0);
    default:
        return default_value;
    }
}

namespace mkw::sdl
{
Sint64 get_number_property(SDL_PropertiesID props, const char *name, Sint64 default_value)
{
    return SDL_GetNumberProperty(props, name, default_value);
}

const char *get_string_property(SDL_PropertiesID props, const char *name, const char *default_value)
{
    return SDL_GetStringProperty(props, name, default_value);
}
} // namespace mkw::sdl

// Strings are copied out to per-name storage that lives as long as the program, so the pointer stays valid after
// the property changes (SDL keeps such strings alive the same way).
extern "C" const char *SDL_GetStringProperty(SDL_PropertiesID props, const char *name, const char *default_value)
{
    Property p;
    if (!find_property(props, name, p))
        return default_value;
    std::string text;
    switch (p.type)
    {
    case SDL_PROPERTY_TYPE_STRING:
        text = p.string;
        break;
    case SDL_PROPERTY_TYPE_NUMBER:
        text = std::to_string(p.number);
        break;
    case SDL_PROPERTY_TYPE_FLOAT:
    {
        char buffer[64];
        std::snprintf(buffer, sizeof(buffer), "%f", static_cast<double>(p.floating));
        text = buffer;
        break;
    }
    case SDL_PROPERTY_TYPE_BOOLEAN:
        text = p.boolean ? "true" : "false";
        break;
    default:
        return default_value;
    }
    static std::mutex lock;
    static std::map<std::string, std::string> persistent;
    std::lock_guard guard(lock);
    return persistent.emplace(text, text).first->second.c_str();
}

// ---- SDL's environment: a copy of the process environment, taken the first time SDL needs it, so later setenv()
// calls are not seen (SDL_getenv reads this copy, as SDL_GetEnvironment documents) ----
namespace
{
const char *sdl_getenv(const char *name)
{
    static const std::map<std::string, std::string> snapshot = [] {
        std::map<std::string, std::string> vars;
        if (environ != nullptr)
            for (char **e = environ; *e != nullptr; ++e)
                if (const char *eq = std::strchr(*e, '='))
                    vars.emplace(std::string(*e, static_cast<size_t>(eq - *e)), eq + 1);
        return vars;
    }();
    auto it = snapshot.find(name);
    return it != snapshot.end() ? it->second.c_str() : nullptr;
}
} // namespace

// ---- hints: an environment variable wins over a hint, unless the hint was set with override priority ----
namespace
{
struct Hint
{
    std::string value;
    SDL_HintPriority priority;
};
std::mutex g_hints_lock;
std::map<std::string, Hint> g_hints;
} // namespace

extern "C" bool SDL_SetHintWithPriority(const char *name, const char *value, SDL_HintPriority priority)
{
    if (name == nullptr || *name == '\0')
        return invalid_param("name");
    if (sdl_getenv(name) != nullptr && priority < SDL_HINT_OVERRIDE)
        return set_error("An environment variable is taking priority");
    std::lock_guard lock(g_hints_lock);
    auto it = g_hints.find(name);
    if (it != g_hints.end() && priority < it->second.priority)
        return false;
    if (value == nullptr)
        g_hints.erase(name);
    else
        g_hints[name] = Hint{value, priority};
    return true;
}

extern "C" bool SDL_SetHint(const char *name, const char *value)
{
    return SDL_SetHintWithPriority(name, value, SDL_HINT_NORMAL);
}

extern "C" const char *SDL_GetHint(const char *name)
{
    if (name == nullptr)
        return nullptr;
    const char *result = sdl_getenv(name);
    std::lock_guard lock(g_hints_lock);
    auto it = g_hints.find(name);
    if (it != g_hints.end() && (result == nullptr || it->second.priority == SDL_HINT_OVERRIDE))
    {
        static std::map<std::string, std::string> persistent; // as SDL_GetPersistentString
        result = persistent.insert_or_assign(it->second.value, it->second.value).first->second.c_str();
    }
    return result;
}

// ---- environment and strings ----
struct SDL_Environment
{
    std::mutex lock;
    std::map<std::string, std::string> vars;
};

extern "C" SDL_Environment *SDL_CreateEnvironment(bool populated)
{
    auto *env = new SDL_Environment;
    if (populated && environ != nullptr)
        for (char **e = environ; *e != nullptr; ++e)
            if (const char *eq = std::strchr(*e, '='))
                env->vars.emplace(std::string(*e, static_cast<size_t>(eq - *e)), eq + 1);
    return env;
}

extern "C" void SDL_DestroyEnvironment(SDL_Environment *env)
{
    delete env;
}

extern "C" bool SDL_UnsetEnvironmentVariable(SDL_Environment *env, const char *name)
{
    if (env == nullptr)
        return invalid_param("env");
    if (name == nullptr || *name == '\0' || std::strchr(name, '=') != nullptr)
        return invalid_param("name");
    std::lock_guard lock(env->lock);
    env->vars.erase(name);
    return true;
}

extern "C" void *SDL_malloc(size_t size)
{
    return std::malloc(size == 0 ? 1 : size); // SDL never returns null for a zero size
}

extern "C" void SDL_free(void *mem)
{
    std::free(mem);
}

extern "C" char *SDL_strdup(const char *str)
{
    const size_t n = std::strlen(str) + 1;
    auto *copy = static_cast<char *>(std::malloc(n));
    if (copy != nullptr)
        std::memcpy(copy, str, n);
    return copy;
}

extern "C" char *SDL_strstr(const char *haystack, const char *needle)
{
    return const_cast<char *>(std::strstr(haystack, needle));
}

extern "C" int SDL_strcasecmp(const char *a, const char *b)
{
    for (;; ++a, ++b)
    {
        const int ca = std::tolower(static_cast<unsigned char>(*a));
        const int cb = std::tolower(static_cast<unsigned char>(*b));
        if (ca != cb || ca == 0)
            return ca - cb;
    }
}

// SDL's generator (SDL_rand_bits_r), seeded from the clock on first use as SDL seeds it.
extern "C" Uint32 SDL_rand_bits(void)
{
    static Uint64 state = 0;
    if (state == 0)
        state = SDL_GetPerformanceCounter();
    state = state * 0xff1cd035ul + 0x05;
    return static_cast<Uint32>(state >> 32);
}

// ---- log ----
extern "C" void SDL_Log(SDL_PRINTF_FORMAT_STRING const char *fmt, ...)
{
    if (fmt == nullptr)
        return;
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
    std::fputc('\n', stderr);
}

// ---- platform, init, threads ----
extern "C" const char *SDL_GetPlatform(void)
{
#if defined(__PROSPERO__)
    return "PlayStation 5";
#else
    return "Linux";
#endif
}

namespace
{
std::mutex g_init_lock;
SDL_InitFlags g_initialized = 0;
} // namespace

// Subsystems need no setup here, but for the gamepads: other devices start on first use. The flags are kept so SDL_WasInit-style checks agree.
extern "C" bool SDL_InitSubSystem(SDL_InitFlags flags)
{
    if (flags & (SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK))
        start_gamepads();
    std::lock_guard lock(g_init_lock);
    if (flags & (SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_GAMEPAD | SDL_INIT_SENSOR | SDL_INIT_AUDIO))
        flags |= SDL_INIT_EVENTS; // as SDL: these bring in the event subsystem
    if (flags & SDL_INIT_GAMEPAD)
        flags |= SDL_INIT_JOYSTICK;
    g_initialized |= flags;
    return true;
}

extern "C" bool SDL_Init(SDL_InitFlags flags)
{
    return SDL_InitSubSystem(flags);
}

extern "C" void SDL_QuitSubSystem(SDL_InitFlags flags)
{
    if (flags & (SDL_INIT_GAMEPAD | SDL_INIT_JOYSTICK))
        stop_gamepads();
    std::lock_guard lock(g_init_lock);
    g_initialized &= ~flags;
}

extern "C" SDL_InitFlags SDL_WasInit(SDL_InitFlags flags)
{
    std::lock_guard lock(g_init_lock);
    return flags == 0 ? g_initialized : (g_initialized & flags);
}

extern "C" void SDL_Quit(void)
{
    stop_gamepads();
    std::lock_guard lock(g_init_lock);
    g_initialized = 0;
}

extern "C" bool SDL_IsMainThread(void)
{
    return std::this_thread::get_id() == g_main_thread;
}

// Not yet: the PS5's thread priorities come with Spike 3's results (SCHED_FIFO for the frame clock). Until then the
// priority is left as it is, and the call reports success so callers carry on, as SDL does on platforms where a
// priority change is only advisory.
extern "C" bool SDL_SetCurrentThreadPriority(SDL_ThreadPriority priority)
{
    (void)priority;
    return true;
}

// ---- time ----
extern "C" Uint64 SDL_GetPerformanceCounter(void)
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<Uint64>(ts.tv_sec) * 1000000000ull + static_cast<Uint64>(ts.tv_nsec);
}

extern "C" Uint64 SDL_GetPerformanceFrequency(void)
{
    return 1000000000ull;
}

extern "C" Uint64 SDL_GetTicksNS(void)
{
    return ticks_ns();
}

extern "C" Uint64 SDL_GetTicks(void)
{
    return ticks_ns() / 1000000ull;
}

extern "C" void SDL_DelayNS(Uint64 ns)
{
    timespec ts{static_cast<time_t>(ns / 1000000000ull), static_cast<long>(ns % 1000000000ull)};
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
    {
    }
}

extern "C" void SDL_Delay(Uint32 ms)
{
    SDL_DelayNS(static_cast<Uint64>(ms) * 1000000ull);
}

// ---- GUIDs (SDL_guid.c) ----
extern "C" void SDL_GUIDToString(SDL_GUID guid, char *pszGUID, int cbGUID)
{
    static const char hex[] = "0123456789abcdef";
    if (pszGUID == nullptr || cbGUID <= 0)
        return;
    for (int i = 0; i < static_cast<int>(sizeof(guid.data)) && i < (cbGUID - 1) / 2; ++i)
    {
        const unsigned char c = guid.data[i];
        *pszGUID++ = hex[c >> 4];
        *pszGUID++ = hex[c & 0x0F];
    }
    *pszGUID = '\0';
}

namespace
{
unsigned char nibble(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return static_cast<unsigned char>(c - '0');
    if (c >= 'A' && c <= 'F')
        return static_cast<unsigned char>(c - 'A' + 10);
    if (c >= 'a' && c <= 'f')
        return static_cast<unsigned char>(c - 'a' + 10);
    return 0; // SDL: an invalid character counts as 0
}
} // namespace

extern "C" SDL_GUID SDL_StringToGUID(const char *pchGUID)
{
    SDL_GUID guid{};
    const size_t len = std::strlen(pchGUID) & ~static_cast<size_t>(1);
    for (size_t i = 0, out = 0; i < len && out < sizeof(guid.data); i += 2, ++out)
        guid.data[out] = static_cast<Uint8>((nibble(static_cast<unsigned char>(pchGUID[i])) << 4) |
                                            nibble(static_cast<unsigned char>(pchGUID[i + 1])));
    return guid;
}

// ---- pixel formats and surfaces ----
extern "C" SDL_PixelFormat SDL_GetPixelFormatForMasks(int bpp, Uint32 r, Uint32 g, Uint32 b, Uint32 a)
{
    struct Entry
    {
        int bpp;
        Uint32 r, g, b, a;
        SDL_PixelFormat format;
    };
    // The packed formats WiiCompiled, aurora and ImGui can ask for (SDL_pixels.c has the full list).
    static const Entry table[] = {
        {32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000, SDL_PIXELFORMAT_ARGB8888},
        {32, 0xFF000000, 0x00FF0000, 0x0000FF00, 0x000000FF, SDL_PIXELFORMAT_RGBA8888},
        {32, 0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000, SDL_PIXELFORMAT_ABGR8888},
        {32, 0x0000FF00, 0x00FF0000, 0xFF000000, 0x000000FF, SDL_PIXELFORMAT_BGRA8888},
        {32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0x00000000, SDL_PIXELFORMAT_XRGB8888},
        {32, 0x000000FF, 0x0000FF00, 0x00FF0000, 0x00000000, SDL_PIXELFORMAT_XBGR8888},
        {24, 0x00FF0000, 0x0000FF00, 0x000000FF, 0x00000000, SDL_PIXELFORMAT_RGB24},
        {24, 0x000000FF, 0x0000FF00, 0x00FF0000, 0x00000000, SDL_PIXELFORMAT_BGR24},
        {16, 0xF800, 0x07E0, 0x001F, 0x0000, SDL_PIXELFORMAT_RGB565},
        {16, 0x7C00, 0x03E0, 0x001F, 0x8000, SDL_PIXELFORMAT_ARGB1555},
    };
    for (const Entry &e : table)
        if (e.bpp == bpp && e.r == r && e.g == g && e.b == b && e.a == a)
            return e.format;
    return SDL_PIXELFORMAT_UNKNOWN;
}

// A surface over the caller's pixels (window icons): the shim never draws to it.
extern "C" SDL_Surface *SDL_CreateSurfaceFrom(int width, int height, SDL_PixelFormat format, void *pixels, int pitch)
{
    if (width < 0)
    {
        invalid_param("width");
        return nullptr;
    }
    if (height < 0)
    {
        invalid_param("height");
        return nullptr;
    }
    auto *surface = static_cast<SDL_Surface *>(std::calloc(1, sizeof(SDL_Surface)));
    surface->flags = SDL_SURFACE_PREALLOCATED;
    surface->format = format;
    surface->w = width;
    surface->h = height;
    surface->pitch = pitch;
    surface->pixels = pixels;
    surface->refcount = 1;
    return surface;
}

extern "C" void SDL_DestroySurface(SDL_Surface *surface)
{
    if (surface != nullptr && --surface->refcount <= 0)
        std::free(surface);
}

// ---- clipboard: the PS5 has none; text set here can be read back, within this run ----
namespace
{
std::mutex g_clip_lock;
std::string g_clipboard;
} // namespace

extern "C" bool SDL_SetClipboardText(const char *text)
{
    std::lock_guard lock(g_clip_lock);
    g_clipboard = text != nullptr ? text : "";
    return true;
}

extern "C" char *SDL_GetClipboardText(void)
{
    std::lock_guard lock(g_clip_lock);
    return SDL_strdup(g_clipboard.c_str()); // the caller frees it, even when empty
}

// ---- things a PS5 app cannot do ----
// WiiCompiled starts a Steam Input helper process on desktop Linux; a PS5 app cannot start processes.
extern "C" SDL_Process *SDL_CreateProcessWithProperties(SDL_PropertiesID props)
{
    (void)props;
    unsupported();
    return nullptr;
}

extern "C" void SDL_DestroyProcess(SDL_Process *process)
{
    (void)process;
}

// WiiCompiled's popup for a broken Config.toml, for desktops without a terminal. It logs the same text first.
extern "C" bool SDL_ShowSimpleMessageBox(SDL_MessageBoxFlags flags, const char *title, const char *message, SDL_Window *window)
{
    (void)flags, (void)title, (void)message, (void)window;
    return unsupported();
}

extern "C" bool SDL_OpenURL(const char *url)
{
    (void)url;
    return unsupported();
}

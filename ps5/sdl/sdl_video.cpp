/*
 * PS5MKWii SDL shim: display, windows, Vulkan surface, OpenGL, the 2D renderer, mouse, keyboard and text input.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The PS5 has one display and shows one full-screen picture, so there is one display and every window is
 * that full screen: its size is the display's whatever was asked. The display's size and rate are the mode the picture is
 * shown in (3840x2160 at 59.94 Hz on the base PS5), asked of the WebGPU layer. The picture itself is Vulkan on VideoOut,
 * owned by the option A layer. There is no mouse, keyboard, OpenGL or SDL 2D renderer: those calls give SDL's
 * documented "not supported" answers, which WiiCompiled and aurora already handle on desktops without them.
 */
#include "sdl_internal.hpp"

#include <SDL3/SDL_vulkan.h>

#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

// ps5/webgpu/include/ps5_webgpu.h. Weak: absent where the shim is built without the layer.
extern "C" __attribute__((weak)) bool ps5wgpu_display_mode(uint32_t *width, uint32_t *height, uint32_t *refresh_millihertz);

using namespace mkw::sdl;

namespace
{
constexpr SDL_DisplayID display_id = 1;

// The display's mode, asked once. aurora makes its window before any WebGPU instance, hence the layer's own question.
// Without the layer (the shim's check on the build machine) or a display: 1080p at 59.94 Hz.
const SDL_DisplayMode &display_mode()
{
    static const SDL_DisplayMode mode = [] {
        uint32_t w = 0, h = 0, millihertz = 0;
        if (ps5wgpu_display_mode == nullptr || !ps5wgpu_display_mode(&w, &h, &millihertz) || w == 0 || h == 0 || millihertz == 0)
            w = 1920, h = 1080, millihertz = 59940;
        // Vulkan rounds to a thousandth of a hertz; the TV rates are 60000/1001 and 120000/1001.
        int numerator = static_cast<int>(millihertz), denominator = 1000;
        if (millihertz == 59940 || millihertz == 119880)
            numerator = millihertz == 59940 ? 60000 : 120000, denominator = 1001;
        const float rate = static_cast<float>(numerator) / static_cast<float>(denominator);
        return SDL_DisplayMode{display_id, SDL_PIXELFORMAT_XRGB8888, static_cast<int>(w), static_cast<int>(h), 1.0f, rate,
                               numerator, denominator, nullptr};
    }();
    return mode;
}

// How much larger than on a 1080p screen text and menus are drawn: 2 at 4K, so they look the same size on a TV.
float display_scale()
{
    return static_cast<float>(display_mode().h) / 1080.0f;
}

bool valid_display(SDL_DisplayID id)
{
    if (id == display_id)
        return true;
    return set_error("Invalid display");
}
} // namespace

struct SDL_Window
{
    SDL_WindowID id;
    std::string title;
    SDL_WindowFlags flags;
    SDL_PropertiesID props;
};

namespace
{
std::mutex g_windows_lock;
std::map<SDL_WindowID, SDL_Window *> g_windows;
SDL_WindowID g_next_window = 1;

bool valid_window(SDL_Window *window)
{
    if (window != nullptr)
        return true;
    return invalid_param("window");
}

void push_window_event(SDL_Window *window, SDL_EventType type)
{
    SDL_Event e{};
    e.window.type = type;
    e.window.windowID = window->id;
    push_event(e);
}
} // namespace

namespace mkw::sdl
{
SDL_Window *only_window()
{
    std::lock_guard lock(g_windows_lock);
    return g_windows.empty() ? nullptr : g_windows.begin()->second;
}
} // namespace mkw::sdl

// ---- displays ----
extern "C" SDL_DisplayID *SDL_GetDisplays(int *count)
{
    auto *ids = static_cast<SDL_DisplayID *>(SDL_malloc(2 * sizeof(SDL_DisplayID)));
    ids[0] = display_id;
    ids[1] = 0;
    if (count != nullptr)
        *count = 1;
    return ids;
}

extern "C" SDL_DisplayID SDL_GetPrimaryDisplay(void)
{
    return display_id;
}

extern "C" const SDL_DisplayMode *SDL_GetDesktopDisplayMode(SDL_DisplayID id)
{
    return valid_display(id) ? &display_mode() : nullptr;
}

extern "C" const SDL_DisplayMode *SDL_GetCurrentDisplayMode(SDL_DisplayID id)
{
    return valid_display(id) ? &display_mode() : nullptr;
}

extern "C" bool SDL_GetClosestFullscreenDisplayMode(SDL_DisplayID id, int w, int h, float refresh_rate,
                                                    bool include_high_density_modes, SDL_DisplayMode *closest)
{
    (void)w, (void)h, (void)refresh_rate, (void)include_high_density_modes;
    if (closest == nullptr)
        return invalid_param("closest");
    if (!valid_display(id))
        return false;
    *closest = display_mode(); // the only mode there is
    return true;
}

extern "C" bool SDL_GetDisplayBounds(SDL_DisplayID id, SDL_Rect *rect)
{
    if (rect == nullptr)
        return invalid_param("rect");
    if (!valid_display(id))
        return false;
    *rect = {0, 0, display_mode().w, display_mode().h};
    return true;
}

extern "C" bool SDL_GetDisplayUsableBounds(SDL_DisplayID id, SDL_Rect *rect)
{
    return SDL_GetDisplayBounds(id, rect);
}

extern "C" float SDL_GetDisplayContentScale(SDL_DisplayID id)
{
    return valid_display(id) ? display_scale() : 0.0f;
}

extern "C" SDL_DisplayOrientation SDL_GetNaturalDisplayOrientation(SDL_DisplayID id)
{
    return valid_display(id) ? SDL_ORIENTATION_LANDSCAPE : SDL_ORIENTATION_UNKNOWN;
}

extern "C" SDL_DisplayOrientation SDL_GetCurrentDisplayOrientation(SDL_DisplayID id)
{
    return SDL_GetNaturalDisplayOrientation(id);
}

extern "C" const char *SDL_GetCurrentVideoDriver(void)
{
    return "ps5";
}

extern "C" bool SDL_DisableScreenSaver(void)
{
    return true; // the PS5's own screen dimming is the system's business
}

extern "C" bool SDL_EnableScreenSaver(void)
{
    return true;
}

// ---- windows ----
extern "C" SDL_Window *SDL_CreateWindowWithProperties(SDL_PropertiesID props)
{
    SDL_WindowFlags flags = static_cast<SDL_WindowFlags>(get_number_property(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, 0));
    if (SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_VULKAN_BOOLEAN, false))
        flags |= SDL_WINDOW_VULKAN;
    if (SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, false))
        flags |= SDL_WINDOW_HIDDEN;
    if (SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, false))
        flags |= SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (flags & SDL_WINDOW_OPENGL)
    {
        set_error("OpenGL support is not available on the PS5");
        return nullptr;
    }
    // Every window is the whole screen and has the input focus.
    flags |= SDL_WINDOW_FULLSCREEN | SDL_WINDOW_INPUT_FOCUS | SDL_WINDOW_BORDERLESS;
    const char *title = get_string_property(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "");
    std::lock_guard lock(g_windows_lock);
    auto *w = new SDL_Window{g_next_window++, title != nullptr ? title : "", flags, SDL_CreateProperties()};
    g_windows[w->id] = w;
    return w;
}

extern "C" SDL_Window *SDL_CreateWindow(const char *title, int w, int h, SDL_WindowFlags flags)
{
    const SDL_PropertiesID props = SDL_CreateProperties();
    SDL_SetStringProperty(props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, h);
    SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(flags));
    SDL_Window *window = SDL_CreateWindowWithProperties(props);
    SDL_DestroyProperties(props);
    return window;
}

extern "C" void SDL_DestroyWindow(SDL_Window *window)
{
    if (window == nullptr)
        return;
    {
        std::lock_guard lock(g_windows_lock);
        g_windows.erase(window->id);
    }
    SDL_DestroyProperties(window->props);
    delete window;
}

extern "C" SDL_WindowID SDL_GetWindowID(SDL_Window *window)
{
    return valid_window(window) ? window->id : 0;
}

extern "C" SDL_Window *SDL_GetWindowFromID(SDL_WindowID id)
{
    std::lock_guard lock(g_windows_lock);
    auto it = g_windows.find(id);
    if (it == g_windows.end())
    {
        set_error("Invalid window");
        return nullptr;
    }
    return it->second;
}

extern "C" SDL_PropertiesID SDL_GetWindowProperties(SDL_Window *window)
{
    return valid_window(window) ? window->props : 0;
}

extern "C" SDL_WindowFlags SDL_GetWindowFlags(SDL_Window *window)
{
    return valid_window(window) ? window->flags : 0;
}

extern "C" SDL_DisplayID SDL_GetDisplayForWindow(SDL_Window *window)
{
    return valid_window(window) ? display_id : 0;
}

extern "C" float SDL_GetWindowDisplayScale(SDL_Window *window)
{
    return valid_window(window) ? display_scale() : 0.0f;
}

extern "C" bool SDL_GetWindowSize(SDL_Window *window, int *w, int *h)
{
    if (!valid_window(window))
        return false;
    if (w != nullptr)
        *w = display_mode().w;
    if (h != nullptr)
        *h = display_mode().h;
    return true;
}

extern "C" bool SDL_GetWindowSizeInPixels(SDL_Window *window, int *w, int *h)
{
    return SDL_GetWindowSize(window, w, h);
}

extern "C" bool SDL_GetWindowPosition(SDL_Window *window, int *x, int *y)
{
    if (!valid_window(window))
        return false;
    if (x != nullptr)
        *x = 0;
    if (y != nullptr)
        *y = 0;
    return true;
}

// Full screen "desktop" mode, which SDL reports as no exclusive mode.
extern "C" const SDL_DisplayMode *SDL_GetWindowFullscreenMode(SDL_Window *window)
{
    (void)valid_window(window);
    return nullptr;
}

extern "C" bool SDL_ShowWindow(SDL_Window *window)
{
    if (!valid_window(window))
        return false;
    if (window->flags & SDL_WINDOW_HIDDEN)
    {
        window->flags &= ~SDL_WINDOW_HIDDEN;
        push_window_event(window, SDL_EVENT_WINDOW_SHOWN);
    }
    return true;
}

extern "C" bool SDL_SetWindowTitle(SDL_Window *window, const char *title)
{
    if (!valid_window(window))
        return false;
    window->title = title != nullptr ? title : "";
    return true;
}

// Requests a full-screen-only display grants by doing nothing: the window already is the whole screen.
extern "C" bool SDL_RaiseWindow(SDL_Window *window)
{
    return valid_window(window);
}
extern "C" bool SDL_RestoreWindow(SDL_Window *window)
{
    return valid_window(window);
}
extern "C" bool SDL_SetWindowFullscreen(SDL_Window *window, bool fullscreen)
{
    (void)fullscreen;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowFullscreenMode(SDL_Window *window, const SDL_DisplayMode *mode)
{
    (void)mode;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowSize(SDL_Window *window, int w, int h)
{
    (void)w, (void)h;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowPosition(SDL_Window *window, int x, int y)
{
    (void)x, (void)y;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowMinimumSize(SDL_Window *window, int min_w, int min_h)
{
    (void)min_w, (void)min_h;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowIcon(SDL_Window *window, SDL_Surface *icon)
{
    (void)icon;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowOpacity(SDL_Window *window, float opacity)
{
    (void)opacity;
    return valid_window(window);
}
extern "C" bool SDL_SetWindowParent(SDL_Window *window, SDL_Window *parent)
{
    (void)parent;
    return valid_window(window);
}

// Not yet: the surface is VK_KHR_display on VideoOut, made by the option A layer, which owns the Vulkan instance.
extern "C" bool SDL_Vulkan_CreateSurface(SDL_Window *window, VkInstance instance,
                                         const struct VkAllocationCallbacks *allocator, VkSurfaceKHR *surface)
{
    (void)window, (void)instance, (void)allocator, (void)surface;
    return set_error("The PS5's Vulkan surface is made by PS5MKWii's WebGPU layer, not yet written");
}

// ---- OpenGL: none on the PS5 ----
extern "C" SDL_GLContext SDL_GL_CreateContext(SDL_Window *window)
{
    (void)window;
    set_error("OpenGL support is not available on the PS5");
    return nullptr;
}
extern "C" bool SDL_GL_DestroyContext(SDL_GLContext context)
{
    (void)context;
    return unsupported();
}
extern "C" SDL_GLContext SDL_GL_GetCurrentContext(void)
{
    return nullptr;
}
extern "C" bool SDL_GL_MakeCurrent(SDL_Window *window, SDL_GLContext context)
{
    (void)window, (void)context;
    return unsupported();
}
extern "C" bool SDL_GL_SetAttribute(SDL_GLAttr attr, int value)
{
    (void)attr, (void)value;
    return unsupported();
}
extern "C" bool SDL_GL_SetSwapInterval(int interval)
{
    (void)interval;
    return unsupported();
}
extern "C" bool SDL_GL_SwapWindow(SDL_Window *window)
{
    (void)window;
    return unsupported();
}

// ---- SDL's 2D renderer (ImGui's SDL renderer backend only): none on the PS5 ----
extern "C" SDL_Renderer *SDL_CreateRendererWithProperties(SDL_PropertiesID props)
{
    (void)props;
    set_error("SDL's 2D renderer is not available on the PS5");
    return nullptr;
}
extern "C" void SDL_DestroyRenderer(SDL_Renderer *renderer)
{
    (void)renderer;
}
extern "C" SDL_Texture *SDL_CreateTexture(SDL_Renderer *renderer, SDL_PixelFormat format, SDL_TextureAccess access, int w, int h)
{
    (void)renderer, (void)format, (void)access, (void)w, (void)h;
    invalid_param("renderer");
    return nullptr;
}
extern "C" void SDL_DestroyTexture(SDL_Texture *texture)
{
    (void)texture;
}
extern "C" bool SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *rect, const void *pixels, int pitch)
{
    (void)texture, (void)rect, (void)pixels, (void)pitch;
    return invalid_param("texture");
}
extern "C" bool SDL_SetTextureBlendMode(SDL_Texture *texture, SDL_BlendMode blendMode)
{
    (void)texture, (void)blendMode;
    return invalid_param("texture");
}
extern "C" bool SDL_SetTextureScaleMode(SDL_Texture *texture, SDL_ScaleMode scaleMode)
{
    (void)texture, (void)scaleMode;
    return invalid_param("texture");
}
extern "C" bool SDL_RenderClear(SDL_Renderer *renderer)
{
    (void)renderer;
    return invalid_param("renderer");
}
extern "C" bool SDL_RenderPresent(SDL_Renderer *renderer)
{
    (void)renderer;
    return invalid_param("renderer");
}
extern "C" bool SDL_RenderGeometryRaw(SDL_Renderer *renderer, SDL_Texture *texture, const float *xy, int xy_stride,
                                      const SDL_FColor *color, int color_stride, const float *uv, int uv_stride,
                                      int num_vertices, const void *indices, int num_indices, int size_indices)
{
    (void)renderer, (void)texture, (void)xy, (void)xy_stride, (void)color, (void)color_stride, (void)uv;
    (void)uv_stride, (void)num_vertices, (void)indices, (void)num_indices, (void)size_indices;
    return invalid_param("renderer");
}
extern "C" bool SDL_GetRenderOutputSize(SDL_Renderer *renderer, int *w, int *h)
{
    (void)renderer, (void)w, (void)h;
    return invalid_param("renderer");
}
extern "C" bool SDL_GetRenderScale(SDL_Renderer *renderer, float *scaleX, float *scaleY)
{
    (void)renderer, (void)scaleX, (void)scaleY;
    return invalid_param("renderer");
}
extern "C" bool SDL_SetRenderScale(SDL_Renderer *renderer, float scaleX, float scaleY)
{
    (void)renderer, (void)scaleX, (void)scaleY;
    return invalid_param("renderer");
}
extern "C" bool SDL_GetRenderViewport(SDL_Renderer *renderer, SDL_Rect *rect)
{
    (void)renderer, (void)rect;
    return invalid_param("renderer");
}
extern "C" bool SDL_SetRenderViewport(SDL_Renderer *renderer, const SDL_Rect *rect)
{
    (void)renderer, (void)rect;
    return invalid_param("renderer");
}
extern "C" bool SDL_RenderViewportSet(SDL_Renderer *renderer)
{
    (void)renderer;
    return invalid_param("renderer");
}
extern "C" bool SDL_GetRenderClipRect(SDL_Renderer *renderer, SDL_Rect *rect)
{
    (void)renderer, (void)rect;
    return invalid_param("renderer");
}
extern "C" bool SDL_SetRenderClipRect(SDL_Renderer *renderer, const SDL_Rect *rect)
{
    (void)renderer, (void)rect;
    return invalid_param("renderer");
}
extern "C" bool SDL_RenderClipEnabled(SDL_Renderer *renderer)
{
    (void)renderer;
    return invalid_param("renderer");
}
extern "C" bool SDL_SetRenderLogicalPresentation(SDL_Renderer *renderer, int w, int h, SDL_RendererLogicalPresentation mode)
{
    (void)renderer, (void)w, (void)h, (void)mode;
    return invalid_param("renderer");
}
extern "C" bool SDL_ConvertEventToRenderCoordinates(SDL_Renderer *renderer, SDL_Event *event)
{
    (void)renderer, (void)event;
    return invalid_param("renderer");
}

// ---- mouse: none on the PS5 ----
struct SDL_Cursor
{
    SDL_SystemCursor id;
};

extern "C" SDL_MouseButtonFlags SDL_GetMouseState(float *x, float *y)
{
    if (x != nullptr)
        *x = 0.0f;
    if (y != nullptr)
        *y = 0.0f;
    return 0;
}
extern "C" SDL_MouseButtonFlags SDL_GetGlobalMouseState(float *x, float *y)
{
    return SDL_GetMouseState(x, y);
}
extern "C" SDL_Window *SDL_GetMouseFocus(void)
{
    return nullptr;
}
extern "C" bool SDL_CaptureMouse(bool enabled)
{
    (void)enabled;
    return unsupported();
}
extern "C" bool SDL_WarpMouseGlobal(float x, float y)
{
    (void)x, (void)y;
    return unsupported();
}
extern "C" void SDL_WarpMouseInWindow(SDL_Window *window, float x, float y)
{
    (void)window, (void)x, (void)y;
}
extern "C" bool SDL_GetWindowRelativeMouseMode(SDL_Window *window)
{
    (void)window;
    return false;
}
extern "C" bool SDL_SetWindowRelativeMouseMode(SDL_Window *window, bool enabled)
{
    (void)window, (void)enabled;
    return unsupported();
}
// Cursors are kept as objects (ImGui makes one per shape) though none is ever drawn.
extern "C" SDL_Cursor *SDL_CreateSystemCursor(SDL_SystemCursor id)
{
    return new SDL_Cursor{id};
}
extern "C" void SDL_DestroyCursor(SDL_Cursor *cursor)
{
    delete cursor;
}
extern "C" bool SDL_SetCursor(SDL_Cursor *cursor)
{
    (void)cursor;
    return true;
}
extern "C" bool SDL_ShowCursor(void)
{
    return true;
}
extern "C" bool SDL_HideCursor(void)
{
    return true;
}

// ---- keyboard and text input: none on the PS5 ----
extern "C" const bool *SDL_GetKeyboardState(int *numkeys)
{
    static const bool keys[SDL_SCANCODE_COUNT] = {};
    if (numkeys != nullptr)
        *numkeys = SDL_SCANCODE_COUNT;
    return keys;
}
extern "C" SDL_Keymod SDL_GetModState(void)
{
    return SDL_KMOD_NONE;
}
extern "C" SDL_Window *SDL_GetKeyboardFocus(void)
{
    return only_window(); // the one window always has the focus
}
// Key names would label keyboard bindings, which a PS5 has none of; SDL answers "" for a key with no name.
extern "C" const char *SDL_GetScancodeName(SDL_Scancode scancode)
{
    (void)scancode;
    return "";
}
extern "C" bool SDL_StartTextInput(SDL_Window *window)
{
    return valid_window(window);
}
extern "C" bool SDL_StopTextInput(SDL_Window *window)
{
    return valid_window(window);
}
extern "C" bool SDL_SetTextInputArea(SDL_Window *window, const SDL_Rect *rect, int cursor)
{
    (void)rect, (void)cursor;
    return valid_window(window);
}

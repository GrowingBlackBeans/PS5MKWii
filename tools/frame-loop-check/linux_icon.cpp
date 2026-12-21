// For the rehearsal only (scripts/frame_loop_check.sh). On Linux WiiCompiled sets its window's icon from a PNG; that code
// is not in the PS5 build (patch 0007), so our SDL shim has none of it. Here there is simply no icon: aurora takes none.
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_surface.h>

extern "C" SDL_IOStream *SDL_IOFromConstMem(const void *, size_t)
{
    return nullptr;
}

extern "C" SDL_Surface *SDL_LoadPNG_IO(SDL_IOStream *, bool)
{
    return nullptr;
}

extern "C" SDL_Surface *SDL_ConvertSurface(SDL_Surface *, SDL_PixelFormat)
{
    return nullptr;
}

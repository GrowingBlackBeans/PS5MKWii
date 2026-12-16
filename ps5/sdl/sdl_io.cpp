/*
 * PS5MKWii SDL shim: file streams (SDL_iostream.h) and the filesystem calls (SDL_filesystem.h).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Streams are stdio files, as SDL's own on Unix (stdio_read, stdio_write, ...), with the same status rules: a short
 * read sets EOF or ERROR, a zero-byte request changes nothing.
 */
#include "sdl_internal.hpp"

#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

using namespace mkw::sdl;

struct SDL_IOStream
{
    FILE *fp;
    SDL_IOStatus status;
};

extern "C" SDL_IOStream *SDL_IOFromFile(const char *file, const char *mode)
{
    if (file == nullptr || *file == '\0')
    {
        invalid_param("file");
        return nullptr;
    }
    if (mode == nullptr || *mode == '\0')
    {
        invalid_param("mode");
        return nullptr;
    }
    FILE *fp = std::fopen(file, mode);
    if (fp == nullptr)
    {
        set_error("Couldn't open %s: %s", file, std::strerror(errno));
        return nullptr;
    }
    return new SDL_IOStream{fp, SDL_IO_STATUS_READY};
}

extern "C" bool SDL_CloseIO(SDL_IOStream *context)
{
    if (context == nullptr)
        return true; // SDL: closing null is a no-op that succeeds
    const bool ok = std::fclose(context->fp) == 0;
    if (!ok)
        set_error("Error writing to datastream: %s", std::strerror(errno));
    delete context;
    return ok;
}

extern "C" size_t SDL_ReadIO(SDL_IOStream *context, void *ptr, size_t size)
{
    if (context == nullptr)
    {
        invalid_param("context");
        return 0;
    }
    if (size == 0)
        return 0; // the status does not change for this
    context->status = SDL_IO_STATUS_READY;
    clear_error();
    const size_t bytes = std::fread(ptr, 1, size, context->fp);
    if (bytes < size)
    {
        if (std::ferror(context->fp))
        {
            if (errno == EAGAIN)
            {
                context->status = SDL_IO_STATUS_NOT_READY;
                std::clearerr(context->fp);
            }
            else
            {
                context->status = SDL_IO_STATUS_ERROR;
                set_error("Error reading from datastream: %s", std::strerror(errno));
            }
        }
        else
            context->status = SDL_IO_STATUS_EOF;
    }
    return bytes;
}

extern "C" size_t SDL_WriteIO(SDL_IOStream *context, const void *ptr, size_t size)
{
    if (context == nullptr)
    {
        invalid_param("context");
        return 0;
    }
    if (size == 0)
        return 0;
    context->status = SDL_IO_STATUS_READY;
    clear_error();
    const size_t bytes = std::fwrite(ptr, 1, size, context->fp);
    if (bytes < size && std::ferror(context->fp))
    {
        context->status = SDL_IO_STATUS_ERROR;
        set_error("Error writing to datastream: %s", std::strerror(errno));
    }
    return bytes;
}

extern "C" Sint64 SDL_SeekIO(SDL_IOStream *context, Sint64 offset, SDL_IOWhence whence)
{
    if (context == nullptr)
    {
        invalid_param("context");
        return -1;
    }
    int origin;
    switch (whence)
    {
    case SDL_IO_SEEK_SET:
        origin = SEEK_SET;
        break;
    case SDL_IO_SEEK_CUR:
        origin = SEEK_CUR;
        break;
    case SDL_IO_SEEK_END:
        origin = SEEK_END;
        break;
    default:
        set_error("Unknown value for 'whence'");
        return -1;
    }
    if (fseeko(context->fp, static_cast<off_t>(offset), origin) != 0)
    {
        set_error("Error seeking in datastream: %s", std::strerror(errno));
        return -1;
    }
    return static_cast<Sint64>(ftello(context->fp));
}

extern "C" Sint64 SDL_TellIO(SDL_IOStream *context)
{
    return SDL_SeekIO(context, 0, SDL_IO_SEEK_CUR);
}

extern "C" Sint64 SDL_GetIOSize(SDL_IOStream *context)
{
    if (context == nullptr)
    {
        invalid_param("context");
        return -1;
    }
    const Sint64 pos = SDL_SeekIO(context, 0, SDL_IO_SEEK_CUR);
    if (pos < 0)
        return -1;
    const Sint64 size = SDL_SeekIO(context, 0, SDL_IO_SEEK_END);
    SDL_SeekIO(context, pos, SDL_IO_SEEK_SET);
    return size;
}

extern "C" bool SDL_FlushIO(SDL_IOStream *context)
{
    if (context == nullptr)
        return invalid_param("context");
    if (std::fflush(context->fp) != 0)
    {
        context->status = SDL_IO_STATUS_ERROR;
        return set_error("Error flushing datastream: %s", std::strerror(errno));
    }
    return true;
}

extern "C" SDL_IOStatus SDL_GetIOStatus(SDL_IOStream *context)
{
    if (context == nullptr)
    {
        invalid_param("context");
        return SDL_IO_STATUS_ERROR;
    }
    return context->status;
}

// Little-endian helpers (the PS5 is little-endian, as x86 always is). As SDL, a failed read still stores the value.
namespace
{
template <typename T> bool read_value(SDL_IOStream *src, T *value)
{
    T data = 0;
    const bool ok = SDL_ReadIO(src, &data, sizeof(data)) == sizeof(data);
    if (value != nullptr)
        *value = data;
    return ok;
}

template <typename T> bool write_value(SDL_IOStream *dst, T value)
{
    return SDL_WriteIO(dst, &value, sizeof(value)) == sizeof(value);
}
} // namespace

extern "C" bool SDL_ReadU8(SDL_IOStream *src, Uint8 *value)
{
    return read_value(src, value);
}
extern "C" bool SDL_ReadU16LE(SDL_IOStream *src, Uint16 *value)
{
    return read_value(src, value);
}
extern "C" bool SDL_ReadU32LE(SDL_IOStream *src, Uint32 *value)
{
    return read_value(src, value);
}
extern "C" bool SDL_WriteU8(SDL_IOStream *dst, Uint8 value)
{
    return write_value(dst, value);
}
extern "C" bool SDL_WriteU16LE(SDL_IOStream *dst, Uint16 value)
{
    return write_value(dst, value);
}
extern "C" bool SDL_WriteU32LE(SDL_IOStream *dst, Uint32 value)
{
    return write_value(dst, value);
}
extern "C" bool SDL_WriteS32LE(SDL_IOStream *dst, Sint32 value)
{
    return write_value(dst, value);
}

// ---- filesystem ----
namespace
{
bool make_one_directory(const char *path)
{
    if (mkdir(path, 0770) == 0)
        return true;
    const int err = errno;
    struct stat st{};
    if (err == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return true; // already there and a directory: success
    return set_error("Can't create directory: %s", std::strerror(err));
}
} // namespace

// As SDL_CreateDirectory: if the path cannot be made at once, make each missing parent first.
extern "C" bool SDL_CreateDirectory(const char *path)
{
    if (path == nullptr)
        return invalid_param("path");
    if (make_one_directory(path))
        return true;
    std::string parents = path;
    if (parents.empty())
        return false;
    if (parents.back() == '/')
    {
        parents.pop_back();
        if (make_one_directory(parents.c_str()))
            return true;
    }
    for (size_t i = 1; i < parents.size(); ++i)
        if (parents[i] == '/')
        {
            const std::string prefix = parents.substr(0, i);
            if (!make_one_directory(prefix.c_str()))
                return false;
        }
    return make_one_directory(parents.c_str());
}

extern "C" bool SDL_RemovePath(const char *path)
{
    if (path == nullptr)
        return invalid_param("path");
    if (std::remove(path) < 0)
    {
        if (errno == ENOENT)
            return true; // already gone
        return set_error("Can't remove path: %s", std::strerror(errno));
    }
    return true;
}

extern "C" bool SDL_RenamePath(const char *oldpath, const char *newpath)
{
    if (oldpath == nullptr)
        return invalid_param("oldpath");
    if (newpath == nullptr)
        return invalid_param("newpath");
    if (std::rename(oldpath, newpath) < 0)
        return set_error("Can't rename path: %s", std::strerror(errno));
    return true;
}

// The folder the app runs from, with a trailing slash. On the PS5 that is the app's own folder, /app0/.
extern "C" const char *SDL_GetBasePath(void)
{
    static const std::string base = [] {
#if defined(__PROSPERO__)
        return std::string("/app0/");
#else
        char buffer[PATH_MAX];
        const ssize_t n = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
        if (n <= 0)
            return std::string();
        std::string exe(buffer, static_cast<size_t>(n));
        return exe.substr(0, exe.rfind('/') + 1);
#endif
    }();
    if (base.empty())
    {
        set_error("Couldn't find the program's folder");
        return nullptr;
    }
    return base.c_str();
}

namespace mkw::sdl
{
const std::string &writable_root()
{
    static const std::string root = [] {
#if defined(__PROSPERO__)
        for (const char *candidate : {"/data", "/mnt/ext1", "/mnt/ext0", "/mnt/usb0"})
            if (access(candidate, W_OK) == 0)
                return std::string(candidate) + "/ps5mkwii/";
        return std::string("/data/ps5mkwii/");
#else
        const char *data = std::getenv("XDG_DATA_HOME");
        if (data != nullptr && *data != '\0')
            return std::string(data) + "/ps5mkwii/";
        const char *home = std::getenv("HOME");
        return std::string(home != nullptr ? home : "/tmp") + "/.local/share/ps5mkwii/";
#endif
    }();
    return root;
}
} // namespace mkw::sdl

// SDL's form, <root>/<org>/<app>/ with the org left out when null or empty, made if missing. The root is
// ps5mkwii/ under the PS5's writable folder (port_config.json's console_storage). No player identity is part of it.
extern "C" char *SDL_GetPrefPath(const char *org, const char *app)
{
    if (app == nullptr)
    {
        invalid_param("app");
        return nullptr;
    }
    std::string path = writable_root();
    if (org != nullptr && *org != '\0')
        path += std::string(org) + "/";
    path += std::string(app) + "/";
    if (!SDL_CreateDirectory(path.c_str()))
        return nullptr;
    return SDL_strdup(path.c_str());
}

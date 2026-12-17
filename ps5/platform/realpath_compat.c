/*
 * PS5MKWii: realpath for the console, worked out by the app itself.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * WiiCompiled's safe save (host_file.h, WriteTarget) and its settings writer (runtime_config.h, WriteSettingFile) start
 * by asking std::filesystem::weakly_canonical for the file's full path, and libc++ answers that with the console's
 * realpath(). On the console both still failed after the lstat and link fixes (17 Dec 2026, firmware 13.60: PS5MKWii's
 * platform-test run 2026-12-17/01: host_file "initial publication failed", runtime_config_io "config update failed"),
 * while every other step of the save (exclusive create, write, fsync, rename, folder fsync) is shown to work on the
 * console (runs 10 and 11). realpath is the one step not yet tested there; the rebuilt platform tests probe it.
 *
 * An app's storage on the PS5 holds no symbolic links (see posix_compat.c on lstat), so a real path is the path made
 * absolute with "." and ".." and repeated slashes taken out, each part checked with stat() as realpath does: a missing
 * part gives stat's errno (ENOENT), a part followed by more that is not a folder gives ENOTDIR. Bound with the linker's
 * --wrap=realpath (the apps' prebuild.sh adds it), as lstat is.
 */
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX /* strict C11 on the build machine hides it; FreeBSD (and the PS5) use 1024 */
#define PATH_MAX 1024
#endif

char *__wrap_realpath(const char *path, char *resolved)
{
    if (path == NULL)
    {
        errno = EINVAL;
        return NULL;
    }
    if (path[0] == '\0')
    {
        errno = ENOENT;
        return NULL;
    }
    char out[PATH_MAX];
    size_t length = 0; /* out[0, length) is the path so far, without a trailing slash; empty means "/" */
    if (path[0] != '/')
    {
        if (getcwd(out, sizeof(out)) == NULL)
            return NULL;
        length = strlen(out);
        while (length > 0 && out[length - 1] == '/')
            --length;
    }
    for (const char *part = path; *part != '\0';)
    {
        while (*part == '/')
            ++part;
        if (*part == '\0')
            break;
        const char *end = part;
        while (*end != '\0' && *end != '/')
            ++end;
        const size_t size = (size_t)(end - part);
        if (size == 1 && part[0] == '.')
        {
            /* stays where it is */
        }
        else if (size == 2 && part[0] == '.' && part[1] == '.')
        {
            while (length > 0 && out[length - 1] != '/')
                --length;
            if (length > 0)
                --length;
        }
        else
        {
            if (length + 1 + size >= sizeof(out))
            {
                errno = ENAMETOOLONG;
                return NULL;
            }
            out[length++] = '/';
            memcpy(out + length, part, size);
            length += size;
            out[length] = '\0';
            struct stat status;
            if (stat(out, &status) != 0)
                return NULL; /* stat's errno: ENOENT for a missing part */
            const char *rest = end;
            while (*rest == '/')
                ++rest;
            if ((*rest != '\0' || *end == '/') && !S_ISDIR(status.st_mode))
            {
                errno = ENOTDIR;
                return NULL;
            }
        }
        part = end;
    }
    if (length == 0)
        out[length++] = '/';
    out[length] = '\0';
    if (resolved == NULL)
    {
        resolved = malloc(length + 1);
        if (resolved == NULL)
        {
            errno = ENOMEM;
            return NULL;
        }
    }
    memcpy(resolved, out, length + 1);
    return resolved;
}

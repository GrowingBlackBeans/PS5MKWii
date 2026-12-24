/*
 * PS5MKWii: functions the console leaves unresolved, worked out by the app itself.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The whole product's breadcrumb trace (21 Dec 2026, firmware 13.60: run 2026-12-21/01, ps5/diagnostics/boot_trace.c)
 * lists the import slots the console left empty at start: fork, isatty, mkstemp, pathconf and readlink. Each is
 * provided, among the SDK's stub libraries, only by libkernel_sys (fork, pathconf, readlink) or libScePosixForWebKit
 * (isatty, mkstemp), so the link accepts it, but a call jumps to address 0. It crashed the product in WiiCompiled's
 * unity_runtime_4 constructors, which load Config.toml and look up the app's folder with readlink("/proc/self/exe").
 * (The one other import only those two provide, fchown, was filled in.) scripts/build_full.sh now refuses any import
 * that only those two libraries provide unless the app defines it.
 *
 * Each answers as the console's storage would: it holds no symbolic links (see posix_compat.c), no file is a terminal,
 * and an app cannot start another process. Bound with --wrap (the apps' prebuild.sh).
 */
#if !defined(__PROSPERO__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* strict C11 on the build machine hides clock_gettime and O_CLOEXEC; the PS5's headers show them */
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* No symbolic links: a path that exists is not one (EINVAL), one that does not exist is ENOENT, as readlink(2) says.
 * But "/proc/self/exe", Linux's way to ask where the program is, gets the console's answer: the app's folder is always
 * mounted at /app0. WiiCompiled finds the files it ships beside the program with it (dsp_coef.bin, wii_bootstrap), and
 * the game does not start without them. */
ssize_t __wrap_readlink(const char *path, char *buffer, size_t size)
{
    static const char self[] = "/app0/eboot.bin";
    if (strcmp(path, "/proc/self/exe") == 0)
    {
        const size_t length = size < sizeof(self) - 1 ? size : sizeof(self) - 1; /* cut short, as readlink(2) does */
        memcpy(buffer, self, length);
        return (ssize_t)length;
    }
    struct stat status;
    if (stat(path, &status) != 0)
        return -1; /* stat's errno */
    errno = EINVAL;
    return -1;
}

/* No terminal on the console: what a program sees when its output goes to a file. */
int __wrap_isatty(int fd)
{
    (void)fd;
    errno = ENOTTY;
    return 0;
}

/* The limits of the console's storage, from FreeBSD's values (sys/syslimits.h); one link per file, as link() is refused. */
long __wrap_pathconf(const char *path, int name)
{
    struct stat status;
    if (stat(path, &status) != 0)
        return -1;
    switch (name)
    {
#ifdef _PC_LINK_MAX
    case _PC_LINK_MAX:
        return 1;
#endif
#ifdef _PC_NAME_MAX
    case _PC_NAME_MAX:
        return 255;
#endif
#ifdef _PC_PATH_MAX
    case _PC_PATH_MAX:
        return 1024;
#endif
#ifdef _PC_PIPE_BUF
    case _PC_PIPE_BUF:
        return 512;
#endif
#ifdef _PC_NO_TRUNC
    case _PC_NO_TRUNC:
        return 1;
#endif
    default:
        errno = EINVAL;
        return -1;
    }
}

/* An app cannot start another process on the console (WiiCompiled's nand_commit test says the same). */
pid_t __wrap_fork(void)
{
    errno = ENOSYS;
    return -1;
}

/* mkstemp(3): the trailing "XXXXXX" replaced until an exclusive create succeeds (open with O_EXCL works: run 10). */
int __wrap_mkstemp(char *template_path)
{
    static const char letters[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    const size_t length = template_path != NULL ? strlen(template_path) : 0;
    if (length < 6 || strcmp(template_path + length - 6, "XXXXXX") != 0)
    {
        errno = EINVAL;
        return -1;
    }
    static uint64_t counter;
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t seed = (uint64_t)now.tv_nsec ^ ((uint64_t)now.tv_sec << 20) ^ ((uint64_t)getpid() << 40);
    for (int attempt = 0; attempt < 1000; ++attempt)
    {
        uint64_t v = seed + (++counter) * 0x9E3779B97F4A7C15ull;
        v ^= v >> 31;
        v *= 0xBF58476D1CE4E5B9ull;
        v ^= v >> 27;
        for (int i = 0; i < 6; ++i)
        {
            template_path[length - 6 + i] = letters[v % (sizeof(letters) - 1)];
            v /= sizeof(letters) - 1;
        }
        const int fd = open(template_path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0 || errno != EEXIST)
            return fd;
    }
    errno = EEXIST;
    return -1;
}

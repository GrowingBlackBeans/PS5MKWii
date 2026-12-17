/*
 * PS5MKWii: POSIX calls the PS5 answers differently from what WiiCompiled (and libc++) expect.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * lstat: on the console, lstat() of a missing file fails with EPERM rather than ENOENT, in /app0 and in /data alike,
 * while stat() and open() report ENOENT (16 Dec 2026, firmware 13.60: PS5MKWii's platform-test runs 10 and 11). libc++'s
 * std::filesystem::symlink_status is built on lstat, and WiiCompiled treats only ENOENT (no_such_file_or_directory) as
 * "not there yet", so every first save and every "is there a save yet" check failed. An app's storage on the PS5 holds no
 * symbolic links, so lstat and stat cannot differ there: this app's lstat is stat.
 *
 * Bound with the linker's --wrap=lstat (the apps' prebuild.sh adds it), as mihawk-99's link recipe binds pthread_create:
 * every call to lstat in the app, WiiCompiled's and libc++'s included, reaches __wrap_lstat. Defining lstat itself would
 * make it an export of the app (a system library defines it too), which the PS5 packaging tool refuses.
 */
struct stat;
int stat(const char *path, struct stat *status);

int __wrap_lstat(const char *path, struct stat *status)
{
    return stat(path, status);
}

/*
 * link: on the console, link() ends the app (16 Dec 2026, firmware 13.60: platform-test run 09). WiiCompiled's own uses
 * are replaced (ps5/patches/wiicompiled/0004: exclusive create, then rename); anything left, such as libc++'s
 * std::filesystem::create_hard_link, now fails with ENOTSUP instead, which callers already handle as a failed save.
 * Bound with --wrap=link.
 */
#include <errno.h>

int __wrap_link(const char *from, const char *to)
{
    (void)from;
    (void)to;
    errno = ENOTSUP;
    return -1;
}

/*
 * symlink: on the console, symlink() ends the app too (17 Dec 2026, firmware 13.60: platform-test run 2026-12-17/07, the
 * symlink_create probe, and host_file_tests reaching its symbolic-link part). WiiCompiled itself never makes one; libc++'s
 * std::filesystem::create_symlink does, and callers handle a refusal (host_file_tests prints "symlink creation
 * unavailable" and goes on). It fails with EPERM, as on a filesystem without links, which is also what the lstat and
 * realpath fixes above assume. Bound with --wrap=symlink.
 */
int __wrap_symlink(const char *target, const char *path)
{
    (void)target;
    (void)path;
    errno = EPERM;
    return -1;
}

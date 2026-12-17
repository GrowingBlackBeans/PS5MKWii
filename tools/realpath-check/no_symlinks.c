/*
 * PS5MKWii, build machine only: symlink() refused, for the native run of WiiCompiled's tests with the PS5 wrappers.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The PS5 wrappers (ps5/platform: lstat answered by stat, realpath worked out without following links) rest on an app's
 * storage holding no symbolic links. host_file_tests makes one when it can and checks it is followed; with creation
 * refused it prints "symlink creation unavailable" and runs everything else, which is the console's situation.
 * Bound with --wrap=symlink in scripts/platform_tests.sh; never linked into a PS5 app.
 */
#include <errno.h>

int __wrap_symlink(const char *target, const char *path)
{
    (void)target;
    (void)path;
    errno = EPERM;
    return -1;
}

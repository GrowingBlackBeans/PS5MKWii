/*
 * PS5MKWii: checks the app's realpath (ps5/platform/realpath_compat.c) against the build machine's own, on a folder
 * with no symbolic links, as on the console. Every case must give the same path, or fail with the same errno.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *   cc -std=c11 -D_GNU_SOURCE main.c ../../ps5/platform/realpath_compat.c -o realpath-check && ./realpath-check <dir>
 */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char *__wrap_realpath(const char *path, char *resolved);

static int failures, checks;

static void check(const char *path)
{
    char want[PATH_MAX], got[PATH_MAX];
    errno = 0;
    const char *w = realpath(path, want);
    const int want_errno = errno;
    errno = 0;
    const char *g = __wrap_realpath(path, got);
    const int got_errno = errno;
    ++checks;
    const int same = (w == NULL && g == NULL && want_errno == got_errno) ||
                     (w != NULL && g != NULL && strcmp(want, got) == 0);
    if (!same)
    {
        ++failures;
        printf("DIFFERENT %s: system %s (errno %d), app %s (errno %d)\n", path, w ? want : "(null)", want_errno,
               g ? got : "(null)", got_errno);
    }
    /* realpath(path, NULL) allocates */
    char *allocated = __wrap_realpath(path, NULL);
    if ((allocated == NULL) != (w == NULL) || (allocated != NULL && strcmp(allocated, want) != 0))
    {
        ++failures;
        printf("DIFFERENT %s with NULL buffer\n", path);
    }
    free(allocated);
}

int main(int argc, char **argv)
{
    if (argc != 2)
        return 2;
    char root[PATH_MAX];
    if (realpath(argv[1], root) == NULL)
        return 2;
    char p[PATH_MAX + 64];
#define AT(...) (snprintf(p, sizeof(p), __VA_ARGS__), p)
    mkdir(AT("%s/a", root), 0755);
    mkdir(AT("%s/a/b", root), 0755);
    close(open(AT("%s/a/file.toml", root), O_WRONLY | O_CREAT | O_TRUNC, 0644));
    const char *cases[] = {
        "%s",          "%s/",           "%s//a///b",         "%s/a/./b/.",       "%s/a/b/..",
        "%s/a/b/../..", "%s/a/file.toml", "%s/a/file.toml/",   "%s/a/file.toml/x", "%s/a/missing",
        "%s/a/missing/..", "%s/a/missing/x", "%s/../../../../..", "%s/a/b/../file.toml",
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
        check(AT(cases[i], root));
    check("/");
    check("");
    if (chdir(root) == 0)
    {
        check(".");
        check("a/b");
        check("./a/../a/file.toml");
        check("missing");
    }
    printf("realpath check: %d of %d the same\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}

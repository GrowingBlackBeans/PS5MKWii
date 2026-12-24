/*
 * PS5MKWii: checks the app's own fork, isatty, mkstemp, pathconf and readlink (ps5/platform/missing_imports.c) against
 * the build machine's, on a folder with no symbolic links, as on the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

ssize_t __wrap_readlink(const char *, char *, size_t);
int __wrap_isatty(int);
long __wrap_pathconf(const char *, int);
pid_t __wrap_fork(void);
int __wrap_mkstemp(char *);

static int checks, failures;
#define CHECK(cond, ...) do { ++checks; if (!(cond)) { ++failures; printf("DIFFERENT: " __VA_ARGS__); printf("\n"); } } while (0)

static void same_readlink(const char *path)
{
    char a[64], b[64];
    errno = 0; const ssize_t x = readlink(path, a, sizeof a); const int ex = errno;
    errno = 0; const ssize_t y = __wrap_readlink(path, b, sizeof b); const int ey = errno;
    CHECK(x == y && ex == ey, "readlink %s: system %zd errno %d, app %zd errno %d", path, x, ex, y, ey);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    const char *root = argv[1];
    char p[4096];
    snprintf(p, sizeof p, "%s/file", root); close(open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644));
    same_readlink(p);
    same_readlink(root);
    snprintf(p, sizeof p, "%s/missing", root); same_readlink(p);
    snprintf(p, sizeof p, "%s/missing/deeper", root); same_readlink(p);
    snprintf(p, sizeof p, "%s/file/below", root); same_readlink(p);

    char self[64] = {0}; /* where the program is, asked Linux's way: on the console always /app0 */
    CHECK(__wrap_readlink("/proc/self/exe", self, sizeof self) == 15 && strcmp(self, "/app0/eboot.bin") == 0, "readlink /proc/self/exe");
    CHECK(__wrap_readlink("/proc/self/exe", self, 5) == 5, "readlink /proc/self/exe cut short");

    const int fd = open(root, O_RDONLY);
    CHECK(__wrap_isatty(fd) == 0 && errno == ENOTTY, "isatty of a folder");
    CHECK(isatty(fd) == 0, "system isatty of a folder");
    close(fd);

    CHECK(__wrap_pathconf(root, _PC_NAME_MAX) == 255, "pathconf NAME_MAX");
    CHECK(__wrap_pathconf(root, _PC_PATH_MAX) == 1024, "pathconf PATH_MAX");
    errno = 0; snprintf(p, sizeof p, "%s/missing", root);
    CHECK(__wrap_pathconf(p, _PC_NAME_MAX) == -1 && errno == ENOENT, "pathconf of a missing path");

    CHECK(__wrap_fork() == -1 && errno == ENOSYS, "fork refused");

    char names[64][4096];
    int made = 0;
    for (int i = 0; i < 64; ++i)
    {
        snprintf(names[i], sizeof names[i], "%s/tmp-XXXXXX", root);
        const int t = __wrap_mkstemp(names[i]);
        if (t >= 0) { ++made; struct stat st; fstat(t, &st); CHECK((st.st_mode & 0777) == 0600, "mkstemp mode"); close(t); }
        CHECK(strstr(names[i], "XXXXXX") == NULL, "mkstemp filled the name");
        for (int j = 0; j < i; ++j) CHECK(strcmp(names[i], names[j]) != 0, "mkstemp repeated a name");
    }
    CHECK(made == 64, "mkstemp made 64 files");
    char bad[] = "tmp-XXXX";
    CHECK(__wrap_mkstemp(bad) == -1 && errno == EINVAL, "mkstemp refuses a short template");
    printf("missing-imports check: %d of %d as expected\n", checks - failures, checks);
    return failures == 0 ? 0 : 1;
}

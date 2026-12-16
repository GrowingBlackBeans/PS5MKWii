/*
 * PS5MKWii: two POSIX calls WiiCompiled's product uses that the PS5's libraries do not provide (16 Dec 2026: the only
 * symbols the full synthetic product still lacked once the WebGPU layer and the SDL shim were in).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Defined here, in the app's own platform archive (linked whole, its symbols kept internal by --exclude-libs=ALL), as
 * no system library defines them: no export is made and none is shadowed.
 */
#include <errno.h>
#include <signal.h> /* siginfo_t */
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/*
 * times: Crypto++'s ThreadUserTimer (third_party/cryptopp/hrtimer.cpp) reads the process's CPU time with it. The process
 * clock gives the same: user time is reported as all of it (the console does not split user and system time here), and
 * the return value counts from an arbitrary start, as POSIX allows.
 */
clock_t times(struct tms *buffer)
{
    struct timespec cpu, now;
    const long tick = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    if (clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &cpu) != 0)
        cpu.tv_sec = cpu.tv_nsec = 0;
    clock_gettime(CLOCK_MONOTONIC, &now);
    if (buffer != NULL)
    {
        buffer->tms_utime = (clock_t)(cpu.tv_sec * tick + cpu.tv_nsec / (1000000000L / tick));
        buffer->tms_stime = 0;
        buffer->tms_cutime = 0;
        buffer->tms_cstime = 0;
    }
    return (clock_t)(now.tv_sec * tick + now.tv_nsec / (1000000000L / tick));
}

/*
 * waitid: WiiCompiled waits on a Steam Input helper process with it (runtime/src/steam_input_layout.cpp), which a PS5 app
 * never starts: an app cannot create processes. There is never a child to wait for.
 */
int waitid(idtype_t type, id_t id, siginfo_t *info, int options)
{
    (void)type;
    (void)id;
    (void)info;
    (void)options;
    errno = ECHILD;
    return -1;
}

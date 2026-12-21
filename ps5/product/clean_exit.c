/*
 * PS5MKWii: how the product ends on the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * When main returns, the startup code (app_crt.cpp) calls exit(): the runtime's exit handler, the destructors of the
 * statics, then _fini, which runs .fini_array. On the console what follows ended in SIGSYS, a system call it refuses, inside
 * a system library and with no function of the app on the stack (21 Dec 2026, firmware 13.60, run 2026-12-21/05). The suspect
 * is the C library's own last step, _exit.
 *
 * So the last entry of .fini_array, when nothing of the app's is left to run, flushes the C streams and asks the system to
 * close the app: sceSystemServiceLoadExec("exit", NULL), the call console homebrew uses for it. If the system refuses, or has
 * not closed the app after five seconds, this returns and exit() goes on as before.
 *
 * In the breadcrumb build (BOOT_TRACE=1) each step is written to boot-trace.txt.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int sceSystemServiceLoadExec(const char *path, char *const arguments[]);
void ps5mkwii_boot_trace_append(const char *text, size_t length) __attribute__((weak));

static void trace(const char *text)
{
    if (ps5mkwii_boot_trace_append != NULL)
        ps5mkwii_boot_trace_append(text, strlen(text));
}

static void close_app(void)
{
    trace("EXIT: _fini's last routine; flushing the C streams\n");
    fflush(NULL);
    trace("EXIT: asking the system to close the app\n");
    const int result = sceSystemServiceLoadExec("exit", NULL);
    char line[96];
    snprintf(line, sizeof(line), "EXIT: the system answered 0x%08x\n", (unsigned)result);
    trace(line);
    if (result == 0)
        sleep(5);
    trace("EXIT: still running; the C library's own exit next\n");
}

/* _fini runs .fini_array backwards and the linker script sorts it by priority, so priority 101, the lowest an app may
 * use, runs last. Placed by section: a destructor attribute may be registered with atexit instead. */
__attribute__((used, section(".fini_array.00101"))) static void (*const close_app_entry)(void) = close_app;

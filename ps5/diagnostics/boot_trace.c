/*
 * PS5MKWii: a breadcrumb trail of an app's start, for a crash that leaves no log.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * 17 Dec 2026: the whole product (PPSA98635) ended at once with the console's error CE-108255-1 and wrote nothing, so
 * it died before WiiCompiled opens its own console.log. Between the console loading the app and that log, the app runs
 * 71 startup routines (C++ constructors and C constructors such as WiiCompiled's CPU check) and the start of main.
 *
 * Built in only on request (scripts/build_full.sh with BOOT_TRACE=1). It writes /data/ps5mkwii/boot-trace.txt, one
 * line per step, each written and flushed to disk before the step runs, so the last line names where the app stopped:
 *   - from the app's .preinit_array (the startup code runs it before any constructor, app_crt.cpp's _init), it runs the
 *     .init_array routines itself, one line before and after each, with the routine's address in the app (map it with
 *     scripts/decode_boot_trace.sh names them). The startup code's own pass over .init_array must then run nothing twice:
 *     the table's pages are made writable (mprotect) and each slot run is set to a routine that does nothing; the
 *     console maps that segment read-only (17 Dec, run 04), so if mprotect is refused the trace calls main itself after
 *     the routines and exits, as _start would, and the startup code's pass never comes;
 *   - main entered (--wrap=main) and main returned (catchReturnFromMain);
 *   - a crash signal before WiiCompiled installs its own handlers: the signal, the faulting address and the instruction.
 * Nothing that identifies the player is written: only step numbers, addresses inside the app, and errno or signal values.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/mman.h>

typedef void (*Initializer)(void);
extern Initializer __init_array_start[] __attribute__((weak));
extern Initializer __init_array_end[] __attribute__((weak));
extern Initializer __preinit_array_start[] __attribute__((weak));
extern char __dso_handle[] __attribute__((weak, visibility("hidden"))); /* the app's link address 0 */
int __real_main(int argc, char **argv, char **envp);
int __wrap_main(int argc, char **argv, char **envp);
void catchReturnFromMain(int status);

static const char kFolder[] = "/data/ps5mkwii";
static const char kTrace[] = "/data/ps5mkwii/boot-trace.txt";

/* An address inside the app, as llvm-nm on the unpackaged ELF shows it: the distance from this function, whose own
 * address in the ELF is the first line of the trace ("anchor"). */
static void anchor(void) {}

void ps5mkwii_boot_trace_append(const char *text, size_t length);
void ps5mkwii_boot_trace_append(const char *text, size_t length)
{
    const int f = open(kTrace, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (f < 0)
        return;
    (void)write(f, text, length);
    (void)fsync(f);
    (void)close(f);
}

/* Formatting without stdio or the allocator: nothing here may depend on what the routines being traced set up. */
struct line
{
    char text[192];
    size_t used;
};

static void put(struct line *l, const char *s)
{
    while (*s != '\0' && l->used + 1 < sizeof(l->text))
        l->text[l->used++] = *s++;
}

static void put_hex(struct line *l, uint64_t v)
{
    char digits[17];
    int n = 0;
    do
    {
        digits[n++] = "0123456789abcdef"[v & 0xf];
        v >>= 4;
    } while (v != 0 && n < 16);
    put(l, "0x");
    while (n > 0 && l->used + 1 < sizeof(l->text))
        l->text[l->used++] = digits[--n];
}

static void put_dec(struct line *l, long v)
{
    char digits[24];
    int n = 0;
    unsigned long u = v < 0 ? (unsigned long)(-v) : (unsigned long)v;
    do
    {
        digits[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u != 0 && n < 22);
    if (v < 0)
        put(l, "-");
    while (n > 0 && l->used + 1 < sizeof(l->text))
        l->text[l->used++] = digits[--n];
}

static void put_offset(struct line *l, const void *address)
{
    const int64_t distance = (int64_t)((uintptr_t)address - (uintptr_t)&anchor);
    put(l, distance < 0 ? "anchor-" : "anchor+");
    put_hex(l, (uint64_t)(distance < 0 ? -distance : distance));
}

static void finish(struct line *l)
{
    put(l, "\n");
    ps5mkwii_boot_trace_append(l->text, l->used);
}

static void nothing(void) {}

static void on_crash(int signal_number, siginfo_t *info, void *context)
{
    struct line l = {.used = 0};
    put(&l, "CRASH signal ");
    put_dec(&l, signal_number);
    put(&l, " address ");
    put_hex(&l, (uint64_t)(uintptr_t)(info != NULL ? info->si_addr : NULL));
#if defined(__PROSPERO__) || defined(__FreeBSD__)
    if (context != NULL)
    {
        const ucontext_t *uc = (const ucontext_t *)context;
        put(&l, " at ");
        put_offset(&l, (const void *)(uintptr_t)uc->uc_mcontext.mc_rip);
    }
#else
    (void)context;
#endif
    finish(&l);
#if defined(__PROSPERO__) || defined(__FreeBSD__)
    /* 21 Dec (run 04): a crash inside a system library names no caller. So the stack above the crash is scanned for
     * words that point into the app (from its start to its startup tables: code and read-only data), most likely the
     * return addresses of the calls that led there: a rough backtrace, nearest first. Up to 24, in 16 KiB. */
    if (context != NULL)
    {
        const ucontext_t *uc = (const ucontext_t *)context;
        const uintptr_t low = (uintptr_t)__dso_handle, high = (uintptr_t)__preinit_array_start;
        const uintptr_t *word = (const uintptr_t *)(uintptr_t)uc->uc_mcontext.mc_rsp;
        int found = 0;
        for (int i = 0; i < 2048 && found < 24 && low != 0 && high > low; ++i)
        {
            const uintptr_t value = word[i];
            if (value > low && value < high)
            {
                struct line s = {.used = 0};
                put(&s, "STACK ");
                put_dec(&s, found++);
                put(&s, " ");
                put_offset(&s, (const void *)value);
                finish(&s);
            }
        }
    }
#endif
    signal(signal_number, SIG_DFL);
    raise(signal_number);
}

/* 17 Dec (run 06): routine 22 called lroundf through an import slot the console had left 0, though the SDK's stub
 * library lists it. So, before any routine runs, every empty slot is listed. The import slots (.got) sit just before
 * .preinit_array in the same segment (the linker script's relro); 64 KiB back from it covers them, and any other 0 word
 * there is dropped by scripts/decode_boot_trace.sh, which keeps only offsets the ELF's import relocations name. */
static void scan_empty_imports(void)
{
    struct line l = {.used = 0};
    if (__preinit_array_start == NULL || __dso_handle == NULL)
    {
        put(&l, "IMPORT SCAN unavailable");
        finish(&l);
        return;
    }
    const uintptr_t base = (uintptr_t)__dso_handle;
    const uint64_t *end = (const uint64_t *)(void *)__preinit_array_start;
    const uint64_t *slot = end - 0x10000 / sizeof(uint64_t);
    put(&l, "IMPORT SCAN base ");
    put_hex(&l, base);
    put(&l, " empty slots (offsets in the ELF):");
    finish(&l);
    l.used = 0;
    int on_line = 0, total = 0;
    for (; slot < end; ++slot)
    {
        if (*slot != 0)
            continue;
        put(&l, on_line == 0 ? "EMPTY" : "");
        put(&l, " ");
        put_hex(&l, (uint64_t)((uintptr_t)slot - base));
        ++total;
        if (++on_line == 8)
        {
            finish(&l);
            l.used = 0;
            on_line = 0;
        }
    }
    if (on_line != 0)
        finish(&l);
    l.used = 0;
    put(&l, "IMPORT SCAN DONE zero words ");
    put_dec(&l, total);
    finish(&l);
}

static void exit_past_destructors(void);

static void trace_start(void)
{
    /* First of all, so that it runs after every exit handler registered from here on: the startup code has registered
     * only the loader's teardown and _fini before this. */
    (void)atexit(exit_past_destructors);
    mkdir(kFolder, 0777);
    const int f = open(kTrace, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (f >= 0)
        (void)close(f);

    struct line l = {.used = 0};
    put(&l, "BOOT-TRACE 1 anchor ");
    put_hex(&l, (uint64_t)(uintptr_t)&anchor);
    put(&l, " (the runtime address; llvm-nm gives its address in the ELF)");
    finish(&l);

    static const int kSignals[] = {SIGILL, SIGSEGV, SIGBUS, SIGFPE, SIGSYS, SIGABRT, SIGTRAP};
    for (size_t i = 0; i < sizeof(kSignals) / sizeof(kSignals[0]); ++i)
    {
        struct sigaction action;
        memset(&action, 0, sizeof(action));
        action.sa_sigaction = on_crash;
        action.sa_flags = SA_SIGINFO;
        sigemptyset(&action.sa_mask);
        sigaction(kSignals[i], &action, NULL);
    }

    scan_empty_imports();

    Initializer *first = __init_array_start, *last = __init_array_end;
    const long count = first != NULL && last != NULL ? (long)(last - first) : 0;
    l.used = 0;
    put(&l, "STARTUP ROUTINES ");
    put_dec(&l, count);
    finish(&l);

    /* The table is in a segment the console maps read-only (17 Dec, run 04: writing a slot crashed). Ask for its pages
     * to be writable; if the console refuses, the routines run here and main is called from here too (below), so
     * the startup code's own pass over the table never comes. */
    bool writable = false;
    if (count > 0)
    {
        const uintptr_t page = (uintptr_t)sysconf(_SC_PAGESIZE) > 0 ? (uintptr_t)sysconf(_SC_PAGESIZE) : 0x4000;
        const uintptr_t from = (uintptr_t)first & ~(page - 1);
        const uintptr_t to = ((uintptr_t)(first + count) + page - 1) & ~(page - 1);
        errno = 0;
        writable = mprotect((void *)from, to - from, PROT_READ | PROT_WRITE) == 0;
        l.used = 0;
        put(&l, writable ? "TABLE WRITABLE (mprotect ok)" : "TABLE READ-ONLY (mprotect errno ");
        if (!writable)
        {
            put_dec(&l, errno);
            put(&l, "): main will be called from the trace");
        }
        finish(&l);
    }

    for (long i = 0; i < count; ++i)
    {
        const Initializer routine = first[i];
        l.used = 0;
        put(&l, "RUN ");
        put_dec(&l, i + 1);
        put(&l, " ");
        put_offset(&l, (const void *)routine);
        finish(&l);
        if (routine != NULL && routine != nothing)
            routine();
        if (writable)
            first[i] = nothing;
        l.used = 0;
        put(&l, "OK ");
        put_dec(&l, i + 1);
        finish(&l);
    }
    l.used = 0;
    put(&l, "STARTUP ROUTINES DONE");
    finish(&l);

    if (!writable && count > 0)
    {
        /* As app_crt.cpp's _start does after _init: main, then catchReturnFromMain, then exit (which runs _fini, already
         * registered with atexit). The real argv is not reachable from here; WiiCompiled reads only options after argv[0]. */
        static char program[] = "/app0/eboot.bin";
        static char *arguments[] = {program, NULL};
        const int status = __wrap_main(1, arguments, NULL);
        catchReturnFromMain(status);
        exit(status);
    }
}

__attribute__((used, section(".preinit_array"))) static Initializer boot_trace_entry = trace_start;

/* The steps of the exit, marked (21 Dec, run 04: a crash after main returned). Exit handlers run last-registered first:
 * the one registered after main returns runs first; the one registered before main runs after the runtime's own
 * handler (which main registers) and before the destructors of the statics built during start-up; the one registered before
 * any routine ran comes after those destructors, then _fini, whose last routine is ps5/product/clean_exit.c. */
static void say(const char *text)
{
    struct line l = {.used = 0};
    put(&l, text);
    finish(&l);
}
static void exit_started(void) { say("EXIT STARTED (the runtime's exit handler next)"); }
static void exit_past_destructors(void) { say("EXIT: every static destructor done; _fini next"); }
static void exit_past_runtime_handler(void) { say("EXIT: runtime's handler done; destructors of start-up statics next"); }

int __wrap_main(int argc, char **argv, char **envp)
{
    say("MAIN ENTERED");
    (void)atexit(exit_past_runtime_handler);
    return __real_main(argc, argv, envp);
}

void catchReturnFromMain(int status)
{
    struct line l = {.used = 0};
    put(&l, "MAIN RETURNED ");
    put_dec(&l, status);
    finish(&l);
    (void)atexit(exit_started);
}

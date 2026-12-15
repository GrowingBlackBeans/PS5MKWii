/*
 * PS5MKWii Spike 1: can the PS5 do what WiiCompiled's guest memory needs?
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Mirrors WiiCompiled's POSIX path (runtime/src/guest_flat_memory.cpp, runtime/src/main.cpp at e91045b):
 *   1 reserve 4 GiB + 64 KiB PROT_NONE at the fixed base 0x1000_0000_0000 (hint, no MAP_FIXED), and must land there
 *   2 create shared, resizable memory for MEM1 (32 MiB) and MEM2 (256 MiB): memfd_create as WiiCompiled does
 *     (from mihawk-99's platform layer), falling back to FreeBSD's shm_open(SHM_ANON)
 *   3 map it twice: a guest view inside the reservation (MAP_FIXED) and a host view anywhere, and check they alias
 *   4 mprotect one guest page read-only; reads must still work
 *   5 (after ~2 s on screen, as it can crash) catch the write fault with a SIGSEGV handler, read the fault address and
 *     whether it was a write, make the page writable again, and resume: the write must then land
 * Each line shows PASS or FAIL and a number. If the app dies at step 5, the photo of lines 1-4 still counts.
 * The same lines go to klog and to /app0/spike-mem.txt. The font has A-Z, 0-9 and space only.
 */

#include "common/screen.hpp"

#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

// From mihawk-99's platform layer (ps5_memfd_create, bound to this name by the full-route link).
extern "C" int memfd_create(const char *name, unsigned int flags);

namespace
{
using Line = std::array<char, 64>;
std::array<Line, 8> lines{};
unsigned line_count = 0;

void say(const char *fmt, unsigned long long a = 0, unsigned long long b = 0) noexcept
{
    if (line_count >= lines.size())
        return;
    std::snprintf(lines[line_count].data(), lines[line_count].size(), fmt, a, b);
    std::printf("PS5MKWii spike-mem: %s\n", lines[line_count].data());
    static FILE *file = std::fopen("/app0/spike-mem.txt", "w"); // folder installs can write here; FTP it back
    if (file != nullptr)
    {
        std::fprintf(file, "%s\n", lines[line_count].data());
        std::fflush(file);
    }
    ++line_count;
}

constexpr std::uintptr_t kBases[] = {0x0000100000000000ull, 0x0000008000000000ull, 0x0000001000000000ull};
constexpr std::size_t kGuestSpace = 0x100000000ull + 0x10000ull;
constexpr std::size_t kMem1 = 32u << 20;
constexpr std::size_t kMem2 = 256u << 20;
constexpr std::size_t kPage = 0x4000; // PS5 pages are 16 KiB; protect a whole one

std::uint8_t *guest = nullptr;  // start of the reservation
std::uint8_t *host1 = nullptr;  // host view of MEM1
std::uint8_t *trap_page = nullptr;
bool basic_ok = false;

volatile sig_atomic_t faults = 0;
volatile std::uintptr_t fault_addr = 0;
volatile int fault_write = -1;

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

bool used_memfd = true;

int make_shared(std::size_t size) noexcept
{
    int fd = memfd_create("ps5mkwii-spike", 0);
    if (fd < 0)
    {
        used_memfd = false;
        fd = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
    }
    if (fd < 0)
        return -errno;
    if (ftruncate(fd, static_cast<off_t>(size)) != 0)
    {
        const int e = errno;
        close(fd);
        return -e;
    }
    return fd;
}

void basic_steps() noexcept
{
    // 1 reserve
    void *got = MAP_FAILED;
    std::uintptr_t landed = 0;
    unsigned which = 0;
    for (; which < 3; ++which)
    {
        got = mmap(reinterpret_cast<void *>(kBases[which]), kGuestSpace, PROT_NONE,
                   MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
        if (got != MAP_FAILED && reinterpret_cast<std::uintptr_t>(got) == kBases[which])
            break;
        if (got != MAP_FAILED)
        {
            landed = reinterpret_cast<std::uintptr_t>(got);
            munmap(got, kGuestSpace);
        }
        got = MAP_FAILED;
    }
    if (got == MAP_FAILED)
    {
        say("1 RESERVE FAIL LANDED %llX ERR %llu", landed, static_cast<unsigned long long>(errno));
        return;
    }
    guest = static_cast<std::uint8_t *>(got);
    say(which == 0 ? "1 RESERVE PASS AT %llX" : "1 RESERVE ALT BASE %llX", kBases[which]);

    // 2 shared sections
    const int fd1 = make_shared(kMem1);
    const int fd2 = make_shared(kMem2);
    if (fd1 < 0 || fd2 < 0)
    {
        say("2 SHARED MEMORY FAIL ERR %llu %llu", static_cast<unsigned long long>(fd1 < 0 ? -fd1 : 0),
            static_cast<unsigned long long>(fd2 < 0 ? -fd2 : 0));
        return;
    }
    say(used_memfd ? "2 MEMFD PASS 32 AND 256 MIB" : "2 SHM ANON PASS 32 AND 256 MIB NO MEMFD");

    // 3 two views (guest MEM1 at guest+0, MEM2 at guest+0x10000000, as on the Wii's physical map)
    void *g1 = mmap(guest, kMem1, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd1, 0);
    void *g2 = mmap(guest + 0x10000000, kMem2, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd2, 0);
    void *h1 = mmap(nullptr, kMem1, PROT_READ | PROT_WRITE, MAP_SHARED, fd1, 0);
    void *h2 = mmap(nullptr, kMem2, PROT_READ | PROT_WRITE, MAP_SHARED, fd2, 0);
    if (g1 != guest || g2 != guest + 0x10000000 || h1 == MAP_FAILED || h2 == MAP_FAILED)
    {
        say("3 ALIAS MAP FAIL ERR %llu", static_cast<unsigned long long>(errno));
        return;
    }
    host1 = static_cast<std::uint8_t *>(h1);
    auto *host2 = static_cast<std::uint8_t *>(h2);
    guest[0x1234] = 0x5A;
    host1[0x5678] = 0xA5;
    guest[0x10000000 + kMem2 - 1] = 0x3C;
    const bool alias = host1[0x1234] == 0x5A && guest[0x5678] == 0xA5 && host2[kMem2 - 1] == 0x3C;
    say(alias ? "3 ALIAS PASS BOTH VIEWS AGREE" : "3 ALIAS FAIL VIEWS DIFFER");
    if (!alias)
        return;

    // 4 protect a guest page read-only; the host view stays writable
    trap_page = guest + 0x100000;
    host1[0x100000] = 0x11;
    if (mprotect(trap_page, kPage, PROT_READ) != 0)
    {
        say("4 MPROTECT FAIL ERR %llu", static_cast<unsigned long long>(errno));
        return;
    }
    const bool readable = *static_cast<volatile std::uint8_t *>(trap_page) == 0x11;
    host1[0x100001] = 0x22; // must not fault: other view
    say(readable ? "4 MPROTECT PASS READ ONLY PAGE" : "4 MPROTECT FAIL READ");
    basic_ok = readable;
}

void on_fault(int, siginfo_t *info, void *context) noexcept
{
    const auto addr = reinterpret_cast<std::uintptr_t>(info != nullptr ? info->si_addr : nullptr);
    const auto page = reinterpret_cast<std::uintptr_t>(trap_page);
    if (addr < page || addr >= page + kPage || faults > 0)
    {
        // Not ours: put the default action back and return, so the fault repeats and the app ends.
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        return;
    }
    faults = faults + 1;
    fault_addr = addr;
#if defined(__x86_64__)
    auto *uc = static_cast<ucontext_t *>(context);
    fault_write = uc != nullptr ? static_cast<int>((uc->uc_mcontext.mc_err >> 1) & 1) : -1;
#else
    (void)context;
#endif
    mprotect(trap_page, kPage, PROT_READ | PROT_WRITE);
}

void fault_step() noexcept
{
    struct sigaction action{};
    action.sa_sigaction = on_fault;
    action.sa_flags = SA_SIGINFO;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGSEGV, &action, nullptr) != 0 || sigaction(SIGBUS, &action, nullptr) != 0)
    {
        say("5 SIGACTION FAIL ERR %llu", static_cast<unsigned long long>(errno));
        return;
    }
    std::printf("PS5MKWii spike-mem: 5 writing to the read-only page now\n");
    *static_cast<volatile std::uint8_t *>(trap_page + 0x40) = 0x77;
    const bool landed = host1[0x100040] == 0x77;
    const bool right = fault_addr == reinterpret_cast<std::uintptr_t>(trap_page + 0x40);
    if (faults == 1 && landed && right && fault_write == 1)
        say("5 FAULT PASS CAUGHT WRITE RESUMED");
    else
        say("5 FAULT PARTIAL N %llu WRITEBIT %llu", static_cast<unsigned long long>(faults),
            static_cast<unsigned long long>(fault_write < 0 ? 9 : fault_write));
    if (!landed || !right)
        say("5 DETAIL LANDED %llu ADDR OK %llu", landed ? 1ull : 0ull, right ? 1ull : 0ull);
}

std::array<char, 48> status{};

void tick(unsigned frame) noexcept
{
    if (frame == 0)
        basic_steps();
    if (frame == 120)
    {
        if (basic_ok)
            fault_step();
        else
            say("5 FAULT SKIPPED");
    }
    std::snprintf(status.data(), status.size(), frame < 120 ? "FAULT TEST IN %u" : "ALIVE FRAME %u",
                  frame < 120 ? (120 - frame) / 60 + 1 : frame);
}

void draw(mkw::screen::Canvas &canvas) noexcept
{
    using mkw::screen::Color;
    canvas.clear(Color::background);
    canvas.text(120, 70, "PS5MKWII SPIKE 1 MEMORY", 8, Color::white);
    canvas.rectangle(120, 175, 1680, 6, Color::white);
    for (unsigned i = 0; i < line_count; ++i)
    {
        const bool pass = std::strstr(lines[i].data(), "PASS") != nullptr;
        canvas.text(120, 220 + i * 95, lines[i].data(), 5, pass ? Color::cyan : Color::yellow);
    }
    canvas.text(120, 980, status.data(), 4, Color::white);
}
} // namespace

int main()
{
    mkw::screen::run_loop(tick, draw, "PS5MKWii spike 1 memory");
}

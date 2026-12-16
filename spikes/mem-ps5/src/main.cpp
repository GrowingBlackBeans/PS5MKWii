/*
 * PS5MKWii Spike 1b: WiiCompiled's guest memory on the PS5's own route.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Spike 1 (16 Dec, firmware 13.60) showed that WiiCompiled's POSIX route cannot work as written: a 4 GiB + 64 KiB
 * PROT_NONE reservation with plain mmap fails with ENOMEM at every base, because anonymous mappings are charged to the
 * app's small "flexible memory" budget even when nothing is behind them. This spike tries the route PS5NS2's
 * emulator already uses on the console: reserve address space only, take "direct memory" (physical memory the app
 * owns), and map it at fixed addresses inside the reservation, the same block twice for WiiCompiled's two views.
 *
 *   0 the budgets: flexible memory configured and free, direct memory total and free (why Spike 1 failed)
 *   1 three ways to reserve the 4 GiB + 64 KiB guest space, each tried at WiiCompiled's base 0x1000_0000_0000 and two
 *     lower ones: plain mmap (Spike 1 again, plus the largest size it allows), FreeBSD's MAP_GUARD, and Sony's
 *     sceKernelReserveVirtualRange. The best that lands exactly on a base is kept.
 *   2 direct memory for MEM1 (32 MiB) and MEM2 (256 MiB)
 *   3 each mapped twice: a guest view at a fixed place inside the reservation (MEM1 at +0, MEM2 at +0x10000000, as on
 *     the Wii) and a host view anywhere; writes through one must show through the other
 *   4 one guest page made read-only (mprotect, or sceKernelMprotect if that refuses); it must still read
 *   5 (after about 2 s on screen, as it can crash) catch the write fault in a SIGSEGV handler, read the address and
 *     the write bit from FreeBSD's mc_err, make the page writable again and resume: the write must then land
 * Every attempt, with its result code, goes to klog and to /app0/spike-mem-ps5.txt; the screen shows a summary.
 * The font has A-Z, 0-9 and space only.
 */

#include "common/screen.hpp"

#include <array>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ps5platform/kernel.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

extern "C" int sceKernelEnableDmemAliasing(void); // libkernel; not in ps5platform/kernel.h

namespace
{
using Line = std::array<char, 72>;
std::array<Line, 12> lines{};
unsigned line_count = 0;
FILE *results = nullptr;

// Every detail goes to the file and klog; lines marked for the screen are also drawn.
void note(bool screen, const char *fmt, ...) noexcept __attribute__((format(printf, 2, 3)));
void note(bool screen, const char *fmt, ...) noexcept
{
    char text[160];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof(text), fmt, args);
    va_end(args);
    std::printf("PS5MKWii spike-mem-ps5: %s\n", text);
    if (results == nullptr)
        results = std::fopen("/app0/spike-mem-ps5.txt", "w"); // folder installs can write here; FTP it back
    if (results != nullptr)
    {
        std::fprintf(results, "%s\n", text);
        std::fflush(results);
    }
    if (screen && line_count < lines.size())
        std::snprintf(lines[line_count++].data(), lines[0].size(), "%s", text);
}

constexpr std::uintptr_t kBases[] = {0x0000100000000000ull, 0x0000008000000000ull, 0x0000001000000000ull};
constexpr std::size_t kGuestSpace = 0x100000000ull + 0x10000ull; // WiiCompiled's 4 GiB + 64 KiB
constexpr std::size_t kMem1 = 32u << 20;
constexpr std::size_t kMem2 = 256u << 20;
constexpr std::size_t kUnit = 0x10000; // direct memory comes in 64 KiB units
constexpr std::size_t kPage = 0x4000;  // PS5 pages are 16 KiB; protect a whole one
constexpr unsigned long long MiB = 1ull << 20;

enum class Route
{
    none,
    mmap_plain,
    map_guard,
    reserve_range
};
const char *route_name(Route r)
{
    switch (r)
    {
    case Route::mmap_plain:
        return "MMAP";
    case Route::map_guard:
        return "MAP GUARD";
    case Route::reserve_range:
        return "RESERVE RANGE";
    default:
        return "NONE";
    }
}

std::uint8_t *guest = nullptr;
std::uint8_t *host1 = nullptr;
std::uint8_t *trap_page = nullptr;
bool basic_ok = false;
bool used_sce_mprotect = false;

volatile sig_atomic_t faults = 0;
volatile std::uintptr_t fault_addr = 0;
volatile int fault_write = -1;

void release(Route r, void *at)
{
    if (r == Route::reserve_range)
        sceKernelMunmap(at, kGuestSpace);
    else
        munmap(at, kGuestSpace);
}

// One attempt to reserve the guest space at a base. Returns where it landed (nullptr on failure); err gets errno or
// the sce result.
void *try_reserve(Route r, std::uintptr_t base, long long &err)
{
    err = 0;
    void *at = reinterpret_cast<void *>(base);
    if (r == Route::reserve_range)
    {
        const int32_t res = sceKernelReserveVirtualRange(&at, kGuestSpace, 0, kUnit);
        if (res != 0)
        {
            err = res;
            return nullptr;
        }
        return at;
    }
    const int flags = r == Route::map_guard ? MAP_GUARD : (MAP_PRIVATE | MAP_ANON);
    void *got = mmap(at, kGuestSpace, PROT_NONE, flags, -1, 0);
    if (got == MAP_FAILED)
    {
        err = errno;
        return nullptr;
    }
    return got;
}

void budgets() noexcept
{
    size_t flex_conf = 0, flex_free = 0, direct_free = 0;
    int64_t direct_where = 0;
    const int32_t a = sceKernelConfiguredFlexibleMemorySize(&flex_conf);
    const int32_t b = sceKernelAvailableFlexibleMemorySize(&flex_free);
    const int64_t direct_total = sceKernelGetDirectMemorySize();
    const int32_t c = sceKernelAvailableDirectMemorySize(0, direct_total, kUnit, &direct_where, &direct_free);
    note(false, "0 budget results %X %X %X", static_cast<unsigned>(a), static_cast<unsigned>(b), static_cast<unsigned>(c));
    note(true, "0 FLEX %llu MIB FREE %llu  DIRECT %llu MIB FREE %llu", flex_conf / MiB, flex_free / MiB,
         static_cast<unsigned long long>(direct_total) / MiB, direct_free / MiB);
}

// The largest plain mmap reservation the budget allows, by halving from 4 GiB (16 MiB steps at the end).
void largest_plain_mmap() noexcept
{
    unsigned long long lo = 0, hi = kGuestSpace;
    while (hi - lo > 16 * MiB)
    {
        const unsigned long long mid = (lo + hi) / 2 & ~(kUnit - 1);
        void *got = mmap(nullptr, mid, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (got != MAP_FAILED)
        {
            munmap(got, mid);
            lo = mid;
        }
        else
            hi = mid;
    }
    note(true, "1 PLAIN MMAP LARGEST ABOUT %llu MIB", lo / MiB);
}

Route reserve_guest() noexcept
{
    struct Found
    {
        void *at = nullptr;
        unsigned base = 0;
    };
    Found found[4];
    for (Route r : {Route::mmap_plain, Route::map_guard, Route::reserve_range})
    {
        for (unsigned i = 0; i < 3; ++i)
        {
            long long err = 0;
            void *at = try_reserve(r, kBases[i], err);
            const bool exact = at == reinterpret_cast<void *>(kBases[i]);
            note(false, "1 %s at %llX: %s %llX err %llX", route_name(r), static_cast<unsigned long long>(kBases[i]),
                 at == nullptr ? "failed" : exact ? "landed exactly" : "landed elsewhere",
                 reinterpret_cast<unsigned long long>(at), static_cast<unsigned long long>(err));
            if (at != nullptr && exact)
            {
                found[static_cast<int>(r)] = {at, i};
                break;
            }
            if (at != nullptr)
                release(r, at);
        }
        const Found &f = found[static_cast<int>(r)];
        if (f.at != nullptr)
            note(true, "1 %s 4 GIB PASS AT %llX", route_name(r), static_cast<unsigned long long>(kBases[f.base]));
        else
            note(true, "1 %s 4 GIB FAIL", route_name(r));
    }
    // Keep the best route (Sony's own, then FreeBSD's, then plain), give the others back.
    Route keep = Route::none;
    for (Route r : {Route::reserve_range, Route::map_guard, Route::mmap_plain})
        if (found[static_cast<int>(r)].at != nullptr && keep == Route::none)
            keep = r;
    for (Route r : {Route::mmap_plain, Route::map_guard, Route::reserve_range})
        if (r != keep && found[static_cast<int>(r)].at != nullptr)
            release(r, found[static_cast<int>(r)].at);
    if (keep != Route::none)
        guest = static_cast<std::uint8_t *>(found[static_cast<int>(keep)].at);
    return keep;
}

bool map_twice(int64_t direct, std::size_t size, std::uint8_t *guest_at, std::uint8_t *&host_at, const char *name)
{
    void *at = guest_at;
    int32_t res = sceKernelMapDirectMemory(&at, size, PROT_READ | PROT_WRITE, MAP_FIXED, direct, kUnit);
    note(false, "3 %s guest view: result %X at %llX", name, static_cast<unsigned>(res), reinterpret_cast<unsigned long long>(at));
    if (res != 0 || at != guest_at)
        return false;
    void *h = nullptr;
    res = sceKernelMapDirectMemory(&h, size, PROT_READ | PROT_WRITE, 0, direct, kUnit);
    if (res != 0)
    {
        // Some firmware wants aliasing switched on before one block is mapped twice.
        const int alias_on = sceKernelEnableDmemAliasing();
        note(false, "3 %s host view refused (%X); sceKernelEnableDmemAliasing %X, retrying", name,
             static_cast<unsigned>(res), static_cast<unsigned>(alias_on));
        h = nullptr;
        res = sceKernelMapDirectMemory(&h, size, PROT_READ | PROT_WRITE, 0, direct, kUnit);
    }
    note(false, "3 %s host view: result %X at %llX", name, static_cast<unsigned>(res), reinterpret_cast<unsigned long long>(h));
    host_at = static_cast<std::uint8_t *>(h);
    return res == 0 && h != nullptr;
}

bool protect(void *at, std::size_t size, int prot)
{
    if (!used_sce_mprotect && mprotect(at, size, prot) == 0)
        return true;
    used_sce_mprotect = true;
    return sceKernelMprotect(at, size, prot) == 0;
}

void basic_steps() noexcept
{
    budgets();
    largest_plain_mmap();
    const Route route = reserve_guest();
    if (route == Route::none)
    {
        note(true, "1 NO ROUTE RESERVES THE GUEST SPACE");
        return;
    }
    note(true, "1 USING %s AT %llX", route_name(route), reinterpret_cast<unsigned long long>(guest));

    // 2 direct memory
    int64_t d1 = 0, d2 = 0;
    const int64_t total = sceKernelGetDirectMemorySize();
    const int32_t r1 = sceKernelAllocateDirectMemory(0, total, kMem1, kUnit, PS5_KERNEL_DIRECT_TYPE_CPU, &d1);
    const int32_t r2 = sceKernelAllocateDirectMemory(0, total, kMem2, kUnit, PS5_KERNEL_DIRECT_TYPE_CPU, &d2);
    note(false, "2 direct memory: MEM1 result %X, MEM2 result %X", static_cast<unsigned>(r1), static_cast<unsigned>(r2));
    if (r1 != 0 || r2 != 0)
    {
        note(true, "2 DIRECT MEMORY FAIL %X %X", static_cast<unsigned>(r1), static_cast<unsigned>(r2));
        return;
    }
    note(true, "2 DIRECT MEMORY PASS 32 AND 256 MIB");

    // 3 two views of each, the guest views inside the reservation as on the Wii's physical map
    std::uint8_t *host2 = nullptr;
    if (!map_twice(d1, kMem1, guest, host1, "MEM1") || !map_twice(d2, kMem2, guest + 0x10000000, host2, "MEM2"))
    {
        note(true, "3 TWO VIEWS FAIL SEE FILE");
        return;
    }
    guest[0x1234] = 0x5A;
    host1[0x5678] = 0xA5;
    guest[0x10000000 + kMem2 - 1] = 0x3C;
    const bool alias = host1[0x1234] == 0x5A && guest[0x5678] == 0xA5 && host2[kMem2 - 1] == 0x3C;
    note(true, alias ? "3 ALIAS PASS BOTH VIEWS AGREE" : "3 ALIAS FAIL VIEWS DIFFER");
    if (!alias)
        return;

    // 4 a read-only guest page; the host view stays writable
    trap_page = guest + 0x100000;
    host1[0x100000] = 0x11;
    if (!protect(trap_page, kPage, PROT_READ))
    {
        note(true, "4 PROTECT FAIL ERR %d", errno);
        return;
    }
    const bool readable = *static_cast<volatile std::uint8_t *>(trap_page) == 0x11;
    host1[0x100001] = 0x22; // must not fault: other view
    note(true, readable ? "4 PROTECT PASS READ ONLY PAGE%s" : "4 PROTECT FAIL READ%s", used_sce_mprotect ? " SCE" : "");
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
    auto *uc = static_cast<ucontext_t *>(context);
    fault_write = uc != nullptr ? static_cast<int>((uc->uc_mcontext.mc_err >> 1) & 1) : -1;
    if (used_sce_mprotect)
        sceKernelMprotect(trap_page, kPage, PROT_READ | PROT_WRITE);
    else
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
        note(true, "5 SIGACTION FAIL ERR %d", errno);
        return;
    }
    note(false, "5 writing to the read-only page now");
    *static_cast<volatile std::uint8_t *>(trap_page + 0x40) = 0x77;
    const bool landed = host1[0x100040] == 0x77;
    const bool right = fault_addr == reinterpret_cast<std::uintptr_t>(trap_page + 0x40);
    if (faults == 1 && landed && right && fault_write == 1)
        note(true, "5 FAULT PASS CAUGHT WRITE RESUMED");
    else
        note(true, "5 FAULT PARTIAL N %d WRITEBIT %d LANDED %d ADDR OK %d", static_cast<int>(faults),
             fault_write < 0 ? 9 : fault_write, landed ? 1 : 0, right ? 1 : 0);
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
            note(true, "5 FAULT SKIPPED");
    }
    std::snprintf(status.data(), status.size(), frame < 120 ? "FAULT TEST IN %u" : "ALIVE FRAME %u",
                  frame < 120 ? (120 - frame) / 60 + 1 : frame);
}

void draw(mkw::screen::Canvas &canvas) noexcept
{
    using mkw::screen::Color;
    canvas.clear(Color::background);
    canvas.text(120, 70, "PS5MKWII SPIKE 1B MEMORY PS5 ROUTE", 6, Color::white);
    canvas.rectangle(120, 160, 1680, 6, Color::white);
    for (unsigned i = 0; i < line_count; ++i)
    {
        const bool pass = std::strstr(lines[i].data(), "PASS") != nullptr || lines[i][0] == '0';
        canvas.text(120, 195 + i * 64, lines[i].data(), 3, pass ? Color::cyan : Color::yellow);
    }
    canvas.text(120, 1000, status.data(), 4, Color::white);
}
} // namespace

int main()
{
    mkw::screen::run_loop(tick, draw, "PS5MKWii spike 1b memory");
}

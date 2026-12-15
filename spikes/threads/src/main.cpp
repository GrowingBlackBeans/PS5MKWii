/*
 * PS5MKWii Spike 3: threads and the frame clock.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * WiiCompiled runs Wii threads as cooperative contexts (libco, amd64 backend), plus real host threads: a timer
 * thread queueing the 59.94 Hz video interrupt and a GX worker. This checks, on the console:
 *   1 libco as WiiCompiled vendors it: its amd64 backend makes a small code array executable with mprotect,
 *     which the PS5 may refuse. Then 1000 round trips between two contexts.
 *   2 std::thread: four threads start, add up work, and join.
 *   3 thread_local: each thread sees its own copy (the SDK uses emulated TLS).
 *   4 the 59.94 Hz tick: a high-priority thread sleeps to absolute deadlines on CLOCK_MONOTONIC for 10 s, and
 *     reports the mean period and the worst lateness, in microseconds (target 16683).
 * Each line shows PASS or FAIL, and goes to klog and to /app0/spike-threads.txt. The font has A-Z, 0-9 and space only.
 */

#include "common/screen.hpp"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <thread>
#include <time.h>

extern "C"
{
#include "libco.h"
}

namespace
{
using Line = std::array<char, 64>;
std::array<Line, 8> lines{};
std::atomic<unsigned> line_count{0};

void say(const char *fmt, long long a = 0, long long b = 0, long long c = 0) noexcept
{
    const unsigned i = line_count.load();
    if (i >= lines.size())
        return;
    std::snprintf(lines[i].data(), lines[i].size(), fmt, a, b, c);
    std::printf("PS5MKWii spike-threads: %s\n", lines[i].data());
    static FILE *file = std::fopen("/app0/spike-threads.txt", "w"); // folder installs can write here; FTP it back
    if (file != nullptr)
    {
        std::fprintf(file, "%s\n", lines[i].data());
        std::fflush(file);
    }
    line_count.store(i + 1);
}

// 1 libco
cothread_t main_co = nullptr;
cothread_t worker_co = nullptr;
unsigned co_rounds = 0;

void co_worker() noexcept
{
    for (;;)
    {
        ++co_rounds;
        co_switch(main_co);
    }
}

void libco_step() noexcept
{
    main_co = co_active();
    worker_co = co_create(256 * 1024, co_worker);
    if (worker_co == nullptr)
    {
        say("1 LIBCO CREATE FAIL");
        return;
    }
    for (int i = 0; i < 1000; ++i)
        co_switch(worker_co);
    say(co_rounds == 1000 ? "1 LIBCO PASS %lld SWITCHES" : "1 LIBCO FAIL %lld OF 1000", co_rounds);
}

// 2 and 3: std::thread and thread_local
thread_local unsigned tls_value = 7;

void threads_step() noexcept
{
    std::atomic<unsigned long long> sum{0};
    std::atomic<unsigned> tls_ok{0};
    std::array<std::thread, 4> pool;
    for (unsigned t = 0; t < pool.size(); ++t)
        pool[t] = std::thread([t, &sum, &tls_ok] {
            if (tls_value == 7)
                tls_ok.fetch_add(1);
            tls_value = 100 + t;
            unsigned long long local = 0;
            for (unsigned i = 1; i <= 1000000; ++i)
                local += i;
            sum.fetch_add(local);
            if (tls_value == 100 + t)
                tls_ok.fetch_add(1);
        });
    for (auto &th : pool)
        th.join();
    const unsigned long long expected = 4ull * 500000500000ull;
    say(sum.load() == expected ? "2 STD THREAD PASS 4 JOINED" : "2 STD THREAD FAIL SUM");
    say(tls_ok.load() == 8 && tls_value == 7 ? "3 THREAD LOCAL PASS" : "3 THREAD LOCAL FAIL %lld", tls_ok.load());
}

// 4 the frame clock
std::atomic<bool> clock_done{false};

long long now_ns() noexcept
{
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<long long>(ts.tv_sec) * 1000000000ll + ts.tv_nsec;
}

void clock_thread() noexcept
{
    sched_param param{};
    param.sched_priority = sched_get_priority_max(SCHED_FIFO);
    const int prio = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);

    constexpr long long period = 1001000000000ll / 60000ll; // 16683333 ns: 59.94 Hz
    constexpr int ticks = 600;                              // about 10 s
    long long deadline = now_ns() + period;
    long long first = 0, last = 0, worst = 0;
    for (int i = 0; i < ticks; ++i)
    {
        timespec ts{static_cast<time_t>(deadline / 1000000000ll), static_cast<long>(deadline % 1000000000ll)};
        while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, nullptr) == EINTR)
        {
        }
        const long long t = now_ns();
        if (t - deadline > worst)
            worst = t - deadline;
        if (i == 0)
            first = t;
        last = t;
        deadline += period;
    }
    const long long mean_us = (last - first) / (ticks - 1) / 1000;
    const bool ok = mean_us >= 16650 && mean_us <= 16720 && worst < 4000000;
    say(ok ? "4 CLOCK PASS MEAN %lld US LATE MAX %lld US" : "4 CLOCK FAIL MEAN %lld US LATE MAX %lld US", mean_us,
        worst / 1000);
    say(prio == 0 ? "4 PRIORITY FIFO SET" : "4 PRIORITY NOT SET ERR %lld", prio);
    clock_done.store(true);
}

std::array<char, 48> status{};

void tick(unsigned frame) noexcept
{
    if (frame == 0)
    {
        libco_step();
        threads_step();
        std::thread(clock_thread).detach();
    }
    std::snprintf(status.data(), status.size(), clock_done.load() ? "DONE FRAME %u" : "MEASURING CLOCK FRAME %u",
                  frame);
}

void draw(mkw::screen::Canvas &canvas) noexcept
{
    using mkw::screen::Color;
    canvas.clear(Color::background);
    canvas.text(120, 70, "PS5MKWII SPIKE 3 THREADS", 8, Color::white);
    canvas.rectangle(120, 175, 1680, 6, Color::white);
    const unsigned n = line_count.load();
    for (unsigned i = 0; i < n; ++i)
    {
        const bool pass = std::strstr(lines[i].data(), "FAIL") == nullptr && std::strstr(lines[i].data(), "NOT") == nullptr;
        canvas.text(120, 220 + i * 95, lines[i].data(), 5, pass ? Color::cyan : Color::yellow);
    }
    canvas.text(120, 980, status.data(), 4, Color::white);
}
} // namespace

int main()
{
    mkw::screen::run_loop(tick, draw, "PS5MKWii spike 3 threads");
}

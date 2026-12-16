/*
 * PS5MKWii: WiiCompiled's own platform tests, on the console.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Every test program of WiiCompiled's MKW_PLATFORM_TESTS_ONLY build is compiled unmodified into this one app,
 * each with its main() renamed and its symbols kept to itself (scripts/platform_tests_build.py). This runner
 * calls them one after another, as ctest would, on a thread with an 8 MiB stack.
 *
 * Results go to /app0/platform-tests.txt (folder installs can write there; FTP it back). Each test's own output
 * goes to /app0/platform-tests-output.txt. A test that ends the app (abort, a crash, exit) leaves a START line
 * with no result: on the next launch it is marked CRASHED and the run carries on with the tests after it.
 * A test program runs at most once per launch (WiiCompiled maps guest memory once per process), so one of its
 * runs may wait for the next launch: the screen then says RELAUNCH. Delete platform-tests.txt to start again. Temporary files go under /app0/platform-tests-tmp.
 * Nothing here identifies the player. The screen font has A-Z, 0-9 and space only.
 */

#include "common/screen.hpp"
#include "platform_tests.h"

#include <array>
#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <pthread.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

namespace
{
constexpr const char *results_path = "/app0/platform-tests.txt";
constexpr const char *output_path = "/app0/platform-tests-output.txt";
constexpr unsigned test_count = sizeof(platform_tests) / sizeof(platform_tests[0]);

enum class State : unsigned char
{
    pending,
    pass,
    fail,
    compile_fail,
    crashed,
};
std::array<State, test_count> states{};
std::atomic<unsigned> current{0};
std::atomic<bool> finished{false};
std::atomic<bool> relaunch{false};
FILE *results = nullptr;

__attribute__((format(printf, 1, 2))) void record(const char *fmt, ...) noexcept
{
    if (results == nullptr)
        return;
    va_list args;
    va_start(args, fmt);
    std::vfprintf(results, fmt, args);
    va_end(args);
    std::fflush(results);
    fsync(fileno(results)); // a test may end the app next; this line must already be on disk
}

// What an earlier launch left: tests with a result keep it, a START with no result was the one that ended the app.
void read_previous() noexcept
{
    FILE *f = std::fopen(results_path, "r");
    if (f == nullptr)
        return;
    std::array<char, 512> line{};
    std::string started;
    while (std::fgets(line.data(), line.size(), f) != nullptr)
    {
        char word[16] = {}, name[128] = {};
        if (std::sscanf(line.data(), "%15s %127s", word, name) != 2)
            continue;
        for (unsigned i = 0; i < test_count; ++i)
        {
            if (std::strcmp(platform_tests[i].name, name) != 0)
                continue;
            if (std::strcmp(word, "START") == 0)
                started = name;
            else if (std::strcmp(word, "PASS") == 0)
                states[i] = State::pass;
            else if (std::strcmp(word, "FAIL") == 0)
                states[i] = State::fail;
            else if (std::strcmp(word, "CRASHED") == 0)
                states[i] = State::crashed;
            else if (std::strcmp(word, "COMPILE") == 0)
                states[i] = State::compile_fail;
            if (std::strcmp(word, "START") != 0 && started == name)
                started.clear();
        }
    }
    std::fclose(f);
    for (unsigned i = 0; i < test_count; ++i)
        if (!started.empty() && started == platform_tests[i].name && states[i] == State::pending)
        {
            states[i] = State::crashed;
            results = std::fopen(results_path, "a");
            record("CRASHED %s ended the app on the last launch\n", platform_tests[i].name);
            std::fclose(results);
            results = nullptr;
        }
}

void *run_all(void *) noexcept
{
    mkdir("/app0/platform-tests-tmp", 0755);
    mkdir("/app0/platform-tests-tmp/home", 0755);
    setenv("TMPDIR", "/app0/platform-tests-tmp", 1);
    setenv("HOME", "/app0/platform-tests-tmp/home", 1);
    // Every test's stdout and stderr go to one file, marked with the test's name.
    const int out = open(output_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (out >= 0)
    {
        dup2(out, 1);
        dup2(out, 2);
    }
    results = std::fopen(results_path, "a");
    std::array<bool, test_count> program_ran{};
    for (unsigned i = 0; i < test_count; ++i)
    {
        current.store(i);
        const PlatformTest &t = platform_tests[i];
        if (states[i] != State::pending)
            continue;
        if (t.fn != nullptr && program_ran[t.program])
        {
            relaunch.store(true); // left pending: it runs on the next launch, in a fresh process
            continue;
        }
        if (t.fn != nullptr)
            program_ran[t.program] = true;
        if (t.fn == nullptr)
        {
            states[i] = State::compile_fail;
            record("COMPILE %s FAIL %s\n", t.name, t.compile_error);
            continue;
        }
        std::printf("==== %s\n", t.name);
        std::fflush(stdout);
        record("START %s\n", t.name);
        std::array<char *, 5> argv{const_cast<char *>("/app0/eboot.bin")};
        for (int a = 0; a < t.arg_count; ++a)
            argv[a + 1] = const_cast<char *>(t.args[a]);
        const int code = t.fn(t.arg_count + 1, argv.data());
        std::fflush(stdout);
        std::fflush(stderr);
        states[i] = code == 0 ? State::pass : State::fail;
        if (code == 0)
            record("PASS %s\n", t.name);
        else
            record("FAIL %s exit code %d\n", t.name, code);
    }
    record(relaunch.load() ? "RELAUNCH the app to run the rest\n" : "DONE all\n");
    finished.store(true);
    return nullptr;
}

void tick(unsigned frame) noexcept
{
    if (frame != 0)
        return;
    read_previous();
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 8u << 20);
    pthread_t thread;
    pthread_create(&thread, &attr, run_all, nullptr);
    pthread_attr_destroy(&attr);
}

// "mkw_nand_save_tests" -> "NAND SAVE"
std::string screen_name(const char *name)
{
    std::string s = name;
    if (s.rfind("mkw_", 0) == 0)
        s.erase(0, 4);
    if (s.size() > 6 && s.compare(s.size() - 6, 6, "_tests") == 0)
        s.erase(s.size() - 6);
    for (char &c : s)
        c = c == '_' ? ' ' : static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

void draw(mkw::screen::Canvas &canvas) noexcept
{
    using mkw::screen::Color;
    canvas.clear(Color::background);
    canvas.text(120, 70, "PS5MKWII PLATFORM TESTS", 8, Color::white);
    canvas.rectangle(120, 175, 1680, 6, Color::white);
    unsigned pass = 0, fail = 0, crashed = 0, compile = 0;
    for (State s : states)
    {
        pass += s == State::pass;
        fail += s == State::fail;
        crashed += s == State::crashed;
        compile += s == State::compile_fail;
    }
    std::array<char, 96> line{};
    std::snprintf(line.data(), line.size(), "PASS %u   FAIL %u   CRASHED %u   NOT BUILT %u   OF %u", pass, fail,
                  crashed, compile, test_count);
    canvas.text(120, 220, line.data(), 5, fail + crashed + compile == 0 ? Color::cyan : Color::yellow);
    if (finished.load() && relaunch.load())
        canvas.text(120, 320, "RELAUNCH THE APP TO FINISH", 5, Color::yellow);
    else if (finished.load())
        canvas.text(120, 320, "DONE  SEND BACK PLATFORM TESTS TXT", 5, Color::white);
    else
    {
        const std::string name = screen_name(platform_tests[current.load()].name);
        std::snprintf(line.data(), line.size(), "RUNNING %s", name.c_str());
        canvas.text(120, 320, line.data(), 5, Color::white);
    }
    // The ones that did not pass, two columns
    unsigned shown = 0;
    for (unsigned i = 0; i < test_count && shown < 14; ++i)
    {
        if (states[i] == State::pass || states[i] == State::pending)
            continue;
        const std::string name = screen_name(platform_tests[i].name);
        canvas.text(120 + (shown % 2) * 860, 430 + (shown / 2) * 80, name, 4, Color::yellow);
        ++shown;
    }
}
} // namespace

int main()
{
    mkw::screen::run_loop(tick, draw, "PS5MKWii platform tests");
}

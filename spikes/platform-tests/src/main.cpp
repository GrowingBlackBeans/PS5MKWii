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
 * runs may wait for the next launch: the screen then says RELAUNCH. A different build starts from the top on its own
 * (the old files are kept as *-previous.txt). Temporary files go under /data/ps5mkwii/platform-tests-tmp, the
 * writable root the game will use (port_config.json), or /app0/platform-tests-tmp if that cannot be made.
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
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <netinet/in.h>
#include <pthread.h>
#include <set>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <climits>

// The console's own realpath, reached past the app's (--wrap=realpath, ps5/platform/realpath_compat.c) for the probe.
extern "C" char *__real_realpath(const char *path, char *resolved);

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

// This build, as one word: results from another build are moved aside rather than continued.
std::string build_stamp()
{
    std::string stamp = __DATE__ "_" __TIME__;
    for (char &c : stamp)
        if (c == ' ' || c == ':')
            c = '_';
    return stamp;
}

std::set<std::string> g_killed_probes;
std::string g_work_dir = "/app0/platform-tests-tmp"; // where the tests and probes write (chosen in run_all) // probes that ended the app on an earlier launch of this build

// What an earlier launch left: tests with a result keep it, a START with no result was the one that ended the app.
// Results from a different build are kept as platform-tests-previous.txt and this launch starts from the top.
void read_previous() noexcept
{
    FILE *f = std::fopen(results_path, "r");
    if (f == nullptr)
        return;
    {
        char word[16] = {}, stamp[64] = {};
        std::array<char, 128> first{};
        const bool same = std::fgets(first.data(), first.size(), f) != nullptr &&
                          std::sscanf(first.data(), "%15s %63s", word, stamp) == 2 &&
                          std::strcmp(word, "BUILD") == 0 && build_stamp() == stamp;
        if (!same)
        {
            std::fclose(f);
            std::rename(results_path, "/app0/platform-tests-previous.txt");
            std::rename(output_path, "/app0/platform-tests-output-previous.txt");
            return;
        }
    }
    std::array<char, 512> line{};
    std::string started;
    std::set<std::string> tried;
    while (std::fgets(line.data(), line.size(), f) != nullptr)
    {
        char word[16] = {}, name[128] = {};
        if (std::sscanf(line.data(), "%15s %127s", word, name) != 2)
            continue;
        // A probe that started (TRY) and never reported ended the app: it is skipped from now on.
        if (std::strcmp(word, "TRY") == 0)
            tried.insert(name);
        else if (std::strcmp(word, "PROBE") == 0)
        {
            tried.erase(name);
            if (std::strstr(line.data(), "ended the app") != nullptr)
                g_killed_probes.insert(name);
        }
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
    for (const std::string &name : tried)
    {
        g_killed_probes.insert(name);
        results = std::fopen(results_path, "a");
        record("PROBE %s ended the app on the last launch, skipped from now on\n", name.c_str());
        std::fclose(results);
        results = nullptr;
    }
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

// The operations the file and network tests rely on, one line each, so a failure has its cause even if a test's
// own message is unclear. Nothing here identifies the player: the paths are the app's own folder.
void probe(const char *what, bool ok)
{
    const int e = errno;
    if (ok)
        record("PROBE %s ok\n", what);
    else
        record("PROBE %s failed errno %d %s\n", what, e, std::strerror(e));
}

// Each probe records TRY before it runs, so one that ends the app is named on the next launch and skipped.
template <typename Body> void try_probe(const char *name, Body body)
{
    if (g_killed_probes.count(name) != 0)
        return;
    record("TRY %s\n", name);
    errno = 0;
    const bool ok = body();
    probe(name, ok);
}

void probe_platform() noexcept
{
    const std::string work = g_work_dir;
    const char *dir = work.c_str();
    record("PROBE work_dir %s\n", dir);
    std::error_code ec;
    const std::string tmp = std::filesystem::temp_directory_path(ec).string();
    record("PROBE temp_directory_path %s\n", ec ? ec.message().c_str() : tmp.c_str());

    try_probe("open_directory", [&] {
        const int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (d >= 0)
            close(d);
        return d >= 0;
    });
    try_probe("fsync_directory", [&] {
        const int d = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        const bool ok = d >= 0 && fsync(d) == 0;
        if (d >= 0)
            close(d);
        return ok;
    });
    const std::string a = std::string(dir) + "/probe-a", b = std::string(dir) + "/probe-b";
    unlink(a.c_str());
    unlink(b.c_str());
    try_probe("create_write_fsync_file", [&] {
        const int f = open(a.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        const bool ok = f >= 0 && write(f, "probe", 5) == 5 && fsync(f) == 0 && fcntl(f, F_GETFL, 0) >= 0;
        if (f >= 0)
            close(f);
        return ok;
    });
    try_probe("rename_file", [&] { return std::rename(a.c_str(), b.c_str()) == 0; });
    // A safe save writes a temporary file and renames it over the old one.
    try_probe("rename_replaces_existing", [&] {
        const int g = open(a.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (g >= 0)
            close(g);
        return std::rename(a.c_str(), b.c_str()) == 0;
    });
    unlink(a.c_str());
    unlink(b.c_str());
    // No hard-link probe: run 09 (16 Dec) confirmed link() ends the app. WiiCompiled uses it in host_file.h,
    // nand_settings.h and nand_api.cpp; an exclusive create is the candidate replacement.
    try_probe("open_exclusive_create", [&] {
        const int g = open(a.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (g >= 0)
            close(g);
        const int again = open(a.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        const bool refused = again < 0 && errno == EEXIST;
        if (again >= 0)
            close(again);
        return g >= 0 && refused;
    });
    unlink(a.c_str());
    // WiiCompiled's safe save opens its temporary file with fopen(..., "wbx"): C11's exclusive mode.
    try_probe("fopen_wbx_new_file", [&] {
        FILE *x = std::fopen(a.c_str(), "wbx");
        if (x != nullptr)
            std::fclose(x);
        return x != nullptr;
    });
    try_probe("fopen_wbx_existing_gives_EEXIST", [&] {
        FILE *x = std::fopen(a.c_str(), "wbx");
        if (x != nullptr)
            std::fclose(x);
        return x == nullptr && errno == EEXIST;
    });
    unlink(a.c_str());
    // A missing file reported EPERM, not ENOENT, under /app0 (run 10). Is that /app0 only, or also the writable root?
    for (const char *root : {"/app0/platform-tests-tmp", "/data/ps5mkwii/platform-tests-tmp"})
    {
        struct stat st{};
        const std::string missing = std::string(root) + "/no-such-file.dat";
        errno = 0;
        const int r = lstat(missing.c_str(), &st);
        record("PROBE lstat_missing_file_in %s result %d errno %d %s\n", root, r, errno, std::strerror(errno));
        errno = 0;
        const int s2 = stat(missing.c_str(), &st);
        record("PROBE stat_missing_file_in %s result %d errno %d %s\n", root, s2, errno, std::strerror(errno));
        errno = 0;
        const int o = open(missing.c_str(), O_RDONLY | O_CLOEXEC);
        record("PROBE open_missing_file_in %s result %d errno %d %s\n", root, o, errno, std::strerror(errno));
        if (o >= 0)
            close(o);
    }
    // The save check (nand_save_probe.h) asks about a file whose folders do not exist yet.
    {
        const std::string missing = std::string(dir) + "/no-such-folder/deeper/file.dat";
        struct stat st{};
        errno = 0;
        const int r = lstat(missing.c_str(), &st);
        record("PROBE lstat_missing_nested result %d errno %d %s\n", r, errno, std::strerror(errno));
        std::error_code sec;
        const auto status = std::filesystem::symlink_status(missing, sec);
        record("PROBE symlink_status_missing_nested type %d error %d %s exists %d\n", static_cast<int>(status.type()),
               sec.value(), sec.message().c_str(), std::filesystem::exists(status) ? 1 : 0);
        const std::string missing_file = std::string(dir) + "/no-such-file.dat";
        std::error_code fec;
        const auto fstatus = std::filesystem::symlink_status(missing_file, fec);
        record("PROBE symlink_status_missing_file type %d error %d %s\n", static_cast<int>(fstatus.type()),
               fec.value(), fec.message().c_str());
    }

    // The safe save starts with std::filesystem::weakly_canonical, which libc++ answers with realpath (17 Dec: host_file
    // and runtime_config_io still failed, every other step of the save works). __real_realpath is the console's own;
    // plain realpath is the app's (ps5/platform/realpath_compat.c, --wrap=realpath). The paths are the app's own folder.
    for (const bool console_own : {true, false})
    {
        const char *name = console_own ? "realpath_console_existing" : "realpath_app_existing";
        if (g_killed_probes.count(name) != 0)
            continue;
        record("TRY %s\n", name);
        char out[PATH_MAX] = {};
        errno = 0;
        const char *r = console_own ? __real_realpath(dir, out) : realpath(dir, out);
        record("PROBE %s result %s errno %d %s\n", name, r != nullptr ? out : "(null)", errno, std::strerror(errno));
    }
    if (g_killed_probes.count("weakly_canonical_new_file") == 0)
    {
        record("TRY weakly_canonical_new_file\n");
        std::error_code wec;
        const auto canonical = std::filesystem::weakly_canonical(std::string(dir) + "/no-such-file.toml", wec);
        record("PROBE weakly_canonical_new_file result %s error %d %s\n", wec ? "(none)" : canonical.c_str(),
               wec.value(), wec.message().c_str());
    }

    // 17 Dec (run 05): with realpath fixed, host_file gets past its first save and then ends the app. What it does next,
    // most important first: the safe save fchmods its temporary file whenever it replaces an existing one (so every
    // save after the first), then the test chmods a file and a folder, asks geteuid, and makes a symbolic link.
    {
        const std::string f = std::string(dir) + "/probe-mode", d = std::string(dir) + "/probe-mode-dir",
                          l = std::string(dir) + "/probe-link";
        unlink(f.c_str());
        unlink(l.c_str());
        rmdir(d.c_str());
        const int made = open(f.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        try_probe("fchmod_file", [&] { return made >= 0 && fchmod(made, 0600) == 0; });
        if (made >= 0)
            close(made);
        try_probe("chmod_file", [&] { return chmod(f.c_str(), 0600) == 0; });
        mkdir(d.c_str(), 0755);
        try_probe("chmod_directory", [&] { return chmod(d.c_str(), 0500) == 0 && chmod(d.c_str(), 0700) == 0; });
        try_probe("geteuid", [&] {
            record("PROBE geteuid_value %d\n", static_cast<int>(geteuid()));
            return true;
        });
        try_probe("symlink_create", [&] { return symlink("probe-mode", l.c_str()) == 0; });
        unlink(l.c_str());
        unlink(f.c_str());
        rmdir(d.c_str());
    }

    int listener = -1;
    sockaddr_in address{};
    socklen_t length = sizeof(address);
    try_probe("tcp_socket", [&] {
        listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        return listener >= 0;
    });
    if (listener >= 0)
    {
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bool bound = false;
        try_probe("tcp_bind_loopback", [&] {
            bound = bind(listener, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0;
            return bound;
        });
        if (bound)
        {
            try_probe("tcp_listen", [&] { return listen(listener, 1) == 0; });
            getsockname(listener, reinterpret_cast<sockaddr *>(&address), &length);
            int peer = -1;
            try_probe("tcp_connect_loopback", [&] {
                peer = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                return peer >= 0 && connect(peer, reinterpret_cast<sockaddr *>(&address), length) == 0;
            });
            // network_receive fails at "accept failed": accept, then switch the accepted socket to non-blocking.
            int accepted = -1;
            try_probe("tcp_accept", [&] {
                accepted = accept(listener, nullptr, nullptr);
                return accepted >= 0;
            });
            if (accepted >= 0)
            {
                try_probe("fcntl_nonblock_accepted", [&] {
                    const int flags = fcntl(accepted, F_GETFL, 0);
                    return flags >= 0 && fcntl(accepted, F_SETFL, flags | O_NONBLOCK) == 0;
                });
                try_probe("ioctl_fionbio_accepted", [&] {
                    int on = 1;
                    return ioctl(accepted, FIONBIO, &on) == 0;
                });
                // Sony's own non-blocking switch for its sockets (SO_NBIO, 0x1200 on the PS4/PS5 network library; from
                // memory, so a candidate until this probe passes).
                try_probe("setsockopt_so_nbio_0x1200_accepted", [&] {
                    int on = 1;
                    return setsockopt(accepted, SOL_SOCKET, 0x1200, &on, sizeof(on)) == 0;
                });
                close(accepted);
            }
            if (peer >= 0)
                close(peer);
            try_probe("socket_created_nonblocking", [&] {
                const int nb = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, IPPROTO_TCP);
                bool ok = nb >= 0;
                if (ok)
                {
                    const int flags = fcntl(nb, F_GETFL, 0);
                    ok = flags >= 0 && (flags & O_NONBLOCK) != 0;
                    close(nb);
                }
                return ok;
            });
        }
        close(listener);
    }
}

void *run_all(void *) noexcept
{
    // Work where the game will write: the writable root's ps5mkwii folder (port_config.json); /app0 if that fails.
    mkdir("/app0/platform-tests-tmp", 0755);
    mkdir("/data/ps5mkwii", 0755);
    mkdir("/data/ps5mkwii/platform-tests-tmp", 0755);
    if (access("/data/ps5mkwii/platform-tests-tmp", W_OK) == 0)
        g_work_dir = "/data/ps5mkwii/platform-tests-tmp";
    mkdir((g_work_dir + "/home").c_str(), 0755);
    setenv("TMPDIR", g_work_dir.c_str(), 1);
    setenv("HOME", (g_work_dir + "/home").c_str(), 1);
    const bool fresh = access(results_path, F_OK) != 0;
    results = std::fopen(results_path, "a");
    if (fresh)
        record("BUILD %s\n", build_stamp().c_str());
    // Every test's output goes to one file, marked with the test's name, without touching descriptors or libc
    // internals: the console refuses dup2 (EPERM, ps5platform/klog.h; run 07 came back empty), and setting FreeBSD's
    // FILE::_file had no effect with the app's own libc.prx (run 08). So, as mihawk-99's klog capture does, the C
    // streams stdout and stderr become a new stream on the file; and libc++'s cout, cerr and clog, which keep the
    // stdio handle they were made with, are pointed at a file buffer on the same file.
    static std::filebuf cpp_out;
    FILE *const c_out = std::fopen(output_path, "a");
    const bool c_ok = c_out != nullptr;
    if (c_ok)
    {
        std::setvbuf(c_out, nullptr, _IOLBF, 0);
        std::fflush(stdout);
        std::fflush(stderr);
        stdout = c_out;
        stderr = c_out;
        std::printf("==== C output captured (%s)\n", build_stamp().c_str());
        std::fflush(stdout);
    }
    const bool cpp_ok = cpp_out.open(output_path, std::ios::out | std::ios::app) != nullptr;
    if (cpp_ok)
    {
        std::cout.rdbuf(&cpp_out);
        std::cerr.rdbuf(&cpp_out);
        std::clog.rdbuf(&cpp_out);
        std::cout.setf(std::ios::unitbuf); // each write lands at once, in order with the C stream
        std::cout << "==== C++ output captured" << std::endl;
    }
    record("OUTPUT capture C %s, C++ %s\n", c_ok ? "on" : "failed", cpp_ok ? "on" : "failed");
    probe_platform();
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
        std::cout.flush();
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

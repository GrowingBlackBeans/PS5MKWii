/*
 * PS5MKWii: the breadcrumb build's last word on an uncaught C++ exception.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * An exception nobody catches ends in std::terminate, then abort: the trace would only say "signal 6". This handler
 * writes the exception's type and message to the trace first ("TERMINATE ..."), then aborts as before. Built only
 * with BOOT_TRACE=1, beside boot_trace.c. The message is the library's own text about a path or a call; the
 * product's paths are fixed folders under /data/ps5mkwii, nothing a player chose.
 */
#include <cstdlib>
#include <cstring>
#include <exception>
#include <typeinfo>

extern "C" void ps5mkwii_boot_trace_append(const char *text, size_t length);

namespace {

void say(const char *text) { ps5mkwii_boot_trace_append(text, std::strlen(text)); }

[[noreturn]] void on_terminate()
{
    const std::exception_ptr current = std::current_exception();
    if (!current) {
        say("TERMINATE without an exception (std::terminate called directly)\n");
    } else {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception &e) {
            say("TERMINATE uncaught ");
            say(typeid(e).name());
            say(": ");
            say(e.what());
            say("\n");
        } catch (...) {
            say("TERMINATE uncaught exception of a type not derived from std::exception\n");
        }
    }
    std::abort();
}

void install() { std::set_terminate(on_terminate); }

__attribute__((used, section(".preinit_array"))) void (*const boot_trace_terminate_entry)() = install;

} // namespace

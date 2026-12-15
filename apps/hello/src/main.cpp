/*
 * PS5MKWii - Phase 0 "hello" gate.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Proves the toolchain: compiled with our pinned SDK, linked with no unresolved imports, fake-signed, packaged,
 * and shown on the console's screen. The drawing code (demo_renderer.*) is the PS5 Native App Boilerplate's
 * (BlackBearReloaded, GPL-3.0-or-later), copied unchanged.
 *
 * It also reports two facts Phase 1 needs, without needing a log file: whether C++ static initialisation ran,
 * and the size of a pointer. The bitmap font has A-Z, 0-9 and space only.
 */

#include "demo_renderer.hpp"

#include <array>
#include <cstdio>

namespace
{
// Set by a static constructor: if the CRT does not run them, the screen says NO.
struct StaticInitProbe
{
    bool ran = false;
    StaticInitProbe() noexcept : ran(true) {}
};
StaticInitProbe static_init_probe;

std::array<char, 48> facts{};

void draw_scene(ps5::demo::Canvas &canvas) noexcept
{
    using ps5::demo::Color;

    canvas.clear(Color::background);
    canvas.rectangle(120, 375, 1680, 8, Color::white);
    canvas.text(120, 90, "PS5MKWII", 14, Color::white);
    canvas.text(120, 245, "PHASE 0 HELLO GATE", 6, Color::white);
    canvas.text(120, 470, facts.data(), 6, Color::cyan);
    canvas.text(120, 600, "TOOLCHAIN LINK SIGN PACKAGE OK", 5, Color::yellow);
}
} // namespace

int main()
{
    std::snprintf(facts.data(), facts.size(), "STATIC INIT %s  POINTER %u BIT", static_init_probe.ran ? "YES" : "NO",
                  static_cast<unsigned>(sizeof(void *) * 8));
    std::printf("PS5MKWii hello: %s\n", facts.data());
    ps5::demo::run(draw_scene, facts.data());
}

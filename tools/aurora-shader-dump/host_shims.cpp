/*
 * PS5MKWii: the two aurora definitions the shader dump needs from files too large to compile here.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * - aurora::g_config lives in lib/aurora.cpp (window, SDL and device start-up); the dump only reads its defaults.
 * - aurora::gfx::align_uniform lives in lib/gfx/recording.cpp and aligns to the device's
 *   minUniformBufferOffsetAlignment. With no device here, use WebGPU's default limit, 256.
 */

#include "internal.hpp"

#include <cstdint>

namespace aurora
{
AuroraConfig g_config{};

namespace gfx
{
uint32_t align_uniform(uint32_t value)
{
    constexpr uint32_t alignment = 256;
    return (value + alignment - 1) & ~(alignment - 1);
}
} // namespace gfx
} // namespace aurora

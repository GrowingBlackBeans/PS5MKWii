/*
 * PS5MKWii: WGSL -> SPIR-V with Tint, for aurora's shaders on Vulkan (no Dawn).
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * aurora writes a WGSL shader per GX configuration while the game runs; on the PS5 this turns it into SPIR-V for
 * RADV. The steps are Tint's own command-line tool's (src/tint/cmd/tint/main.cc at Dawn 1155e0ed: Parse,
 * ProgramToLoweredIR, GenerateBindings, GenerateResourceTableConfig, spirv::writer::Generate), one entry point per
 * module, as Vulkan pipelines take them.
 */
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mkw::tint_compile
{
// Call once before the first compile.
void initialize();

// Compiles one entry point of a WGSL module. Returns false and sets `error` on failure.
bool wgsl_to_spirv(std::string_view wgsl, const char *entry_point, std::vector<uint32_t> &spirv, std::string &error);
} // namespace mkw::tint_compile

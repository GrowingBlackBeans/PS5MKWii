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
// Names what the SPIR-V depends on besides the WGSL: Tint's version (Dawn's commit, as in port_config.json) and the options
// in tint_compile.cpp. SPIR-V saved under another name is not reused: raise the last number when those options change.
inline constexpr char output_version[] = "dawn-1155e0ed531126f33a1279afa029349651ca1c93-options-1";

// Call once before the first compile.
void initialize();

// Compiles one entry point of a WGSL module. Returns false and sets `error` on failure.
bool wgsl_to_spirv(std::string_view wgsl, const char *entry_point, std::vector<uint32_t> &spirv, std::string &error);

// Every entry point of a WGSL module, each compiled to its own SPIR-V, from one parse.
enum class Stage
{
    vertex,
    fragment,
    compute
};
struct EntryPoint
{
    std::string name;
    Stage stage = Stage::vertex;
    std::vector<uint32_t> spirv;
};
bool wgsl_to_spirv_all(std::string_view wgsl, std::vector<EntryPoint> &entry_points, std::string &error);
} // namespace mkw::tint_compile

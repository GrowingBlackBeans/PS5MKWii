/*
 * PS5MKWii: WGSL -> SPIR-V with Tint. See tint_compile.hpp.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "tint_compile.hpp"

#include "src/tint/api/helpers/generate_bindings.h"
#include "src/tint/api/tint.h"
#include "src/tint/lang/core/ir/transform/resource_table_helper.h"
#include "src/tint/lang/spirv/writer/writer.h"
#include "src/tint/lang/wgsl/reader/program_to_ir/program_to_ir.h"
#include "src/tint/lang/wgsl/reader/reader.h"

#include <sstream>

namespace mkw::tint_compile
{
void initialize()
{
    tint::Initialize();
}

bool wgsl_to_spirv(std::string_view wgsl, const char *entry_point, std::vector<uint32_t> &spirv, std::string &error)
{
    tint::Source::File file("aurora.wgsl", std::string(wgsl));
    tint::wgsl::reader::Options parse_options;
    // As Tint's own tool parses: aurora uses language features outside the WebGPU default set (its per-draw
    // `var<immediate>` block needs immediate_address_space). Dawn grants them for the device aurora asks for.
    parse_options.allowed_features = tint::wgsl::AllowedFeatures::Everything();
    tint::Program program = tint::wgsl::reader::Parse(&file, parse_options);
    if (!program.IsValid())
    {
        std::ostringstream s;
        s << "parse: " << program.Diagnostics().Str();
        error = s.str();
        return false;
    }
    // A fresh IR per entry point: the SPIR-V writer changes the module it is given.
    auto ir = tint::wgsl::reader::ProgramToLoweredIR(program);
    if (ir != tint::Success)
    {
        std::ostringstream s;
        s << "IR: " << ir.Failure();
        error = s.str();
        return false;
    }
    tint::spirv::writer::Options options;
    options.entry_point_name = entry_point;
    options.bindings = tint::GenerateBindings(ir.Get(), entry_point, false, false, {});
    options.resource_table = tint::core::ir::transform::GenerateResourceTableConfig(ir.Get(), false);
    auto result = tint::spirv::writer::Generate(ir.Get(), options);
    if (result != tint::Success)
    {
        std::ostringstream s;
        s << "SPIR-V: " << result.Failure();
        error = s.str();
        return false;
    }
    spirv = std::move(result.Get().spirv);
    return true;
}
} // namespace mkw::tint_compile

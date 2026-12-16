/*
 * PS5MKWii: WGSL -> SPIR-V with Tint. See tint_compile.hpp.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include "tint_compile.hpp"

#include "src/tint/api/helpers/generate_bindings.h"
#include "src/tint/api/tint.h"
#include "src/tint/lang/core/ir/transform/resource_table_helper.h"
#include "src/tint/lang/spirv/writer/writer.h"
#include "src/tint/lang/wgsl/inspector/inspector.h"
#include "src/tint/lang/wgsl/reader/program_to_ir/program_to_ir.h"
#include "src/tint/lang/wgsl/reader/reader.h"

#include <sstream>

namespace mkw::tint_compile
{
void initialize()
{
    tint::Initialize();
}

namespace
{
bool parse(std::string_view wgsl, tint::Program &program, std::string &error)
{
    tint::Source::File file("aurora.wgsl", std::string(wgsl));
    tint::wgsl::reader::Options parse_options;
    // As Tint's own tool parses: aurora uses language features outside the WebGPU default set (its per-draw
    // `var<immediate>` block needs immediate_address_space). Dawn grants them for the device aurora asks for.
    parse_options.allowed_features = tint::wgsl::AllowedFeatures::Everything();
    program = tint::wgsl::reader::Parse(&file, parse_options);
    if (!program.IsValid())
    {
        std::ostringstream s;
        s << "parse: " << program.Diagnostics().Str();
        error = s.str();
        return false;
    }
    return true;
}

bool generate(const tint::Program &program, const char *entry_point, std::vector<uint32_t> &spirv, std::string &error)
{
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
        s << "SPIR-V (" << entry_point << "): " << result.Failure();
        error = s.str();
        return false;
    }
    spirv = std::move(result.Get().spirv);
    return true;
}
} // namespace

bool wgsl_to_spirv(std::string_view wgsl, const char *entry_point, std::vector<uint32_t> &spirv, std::string &error)
{
    tint::Program program;
    return parse(wgsl, program, error) && generate(program, entry_point, spirv, error);
}

bool wgsl_to_spirv_all(std::string_view wgsl, std::vector<EntryPoint> &entry_points, std::string &error)
{
    tint::Program program;
    if (!parse(wgsl, program, error))
        return false;
    tint::inspector::Inspector inspector(program);
    entry_points.clear();
    for (const auto &ep : inspector.GetEntryPoints())
    {
        EntryPoint out;
        out.name = ep.name;
        out.stage = ep.stage == tint::inspector::PipelineStage::kVertex     ? Stage::vertex
                    : ep.stage == tint::inspector::PipelineStage::kFragment ? Stage::fragment
                                                                            : Stage::compute;
        if (!generate(program, ep.name.c_str(), out.spirv, error))
            return false;
        entry_points.push_back(std::move(out));
    }
    if (entry_points.empty())
    {
        error = "no entry point";
        return false;
    }
    return true;
}
} // namespace mkw::tint_compile

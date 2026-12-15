/*
 * PS5MKWii: dump real aurora GX shaders as WGSL, on the build machine.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * aurora (WiiCompiled's renderer) writes one WGSL shader per GX configuration at run time
 * (aurora::gx::build_shader_source in lib/gx/shader.cpp). This tool compiles that code unmodified and calls it for
 * a few GX setups typical of a Wii game, so Spike 2 part B can take real aurora output through Tint to SPIR-V and
 * build pipelines from it on the PS5. The configurations are written here; nothing comes from a game.
 *
 * Usage: aurora-shader-dump <output dir>   writes <name>.wgsl for each configuration
 */

#include "gx/gx.hpp"

#include <cstdint>
#include <cstdio>
#include <string>

using namespace aurora::gx;

namespace
{
void attr(ShaderConfig &c, GXAttr a, u8 cnt, u8 type, u8 &offset, u8 size)
{
    auto &at = c.attrs[a];
    at.attrType = GX_DIRECT;
    at.cnt = cnt;
    at.compType = type;
    at.offset = offset;
    offset = static_cast<u8>(offset + size);
}

// Position + vertex colour, one stage passing the rasterised colour through (untextured UI, flat geometry).
ShaderConfig vertex_colour()
{
    ShaderConfig c{};
    u8 off = 0;
    attr(c, GX_VA_POS, 3, GX_F32, off, 12);
    attr(c, GX_VA_CLR0, 4, GX_RGBA8, off, 4);
    c.vtxStride = off;
    c.colorChannels[0].matSrc = GX_SRC_VTX;
    c.colorChannels[1].matSrc = GX_SRC_VTX;
    auto &s = c.tevStages[0];
    s.colorPass = {GX_CC_ZERO, GX_CC_ZERO, GX_CC_ZERO, GX_CC_RASC};
    s.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA};
    s.channelId = GX_COLOR0A0;
    c.tevStageCount = 1;
    return c;
}

// Texture modulated by vertex colour: the most common Wii material (HUD, sprites, simple models).
ShaderConfig textured_modulate()
{
    ShaderConfig c{};
    u8 off = 0;
    attr(c, GX_VA_POS, 3, GX_F32, off, 12);
    attr(c, GX_VA_CLR0, 4, GX_RGBA8, off, 4);
    attr(c, GX_VA_TEX0, 2, GX_F32, off, 8);
    c.vtxStride = off;
    c.colorChannels[0].matSrc = GX_SRC_VTX;
    c.colorChannels[1].matSrc = GX_SRC_VTX;
    c.tcgs[0].type = GX_TG_MTX2x4;
    c.tcgs[0].src = GX_TG_TEX0;
    auto &s = c.tevStages[0];
    s.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO};
    s.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
    s.texCoordId = GX_TEXCOORD0;
    s.texMapId = GX_TEXMAP0;
    s.channelId = GX_COLOR0A0;
    c.tevStageCount = 1;
    return c;
}

// Lit, textured, two TEV stages with a constant colour, alpha test and fog: a heavier 3D material.
ShaderConfig lit_two_stage_fog()
{
    ShaderConfig c{};
    u8 off = 0;
    attr(c, GX_VA_POS, 3, GX_F32, off, 12);
    attr(c, GX_VA_NRM, 3, GX_F32, off, 12);
    attr(c, GX_VA_TEX0, 2, GX_F32, off, 8);
    c.vtxStride = off;
    c.colorChannels[0].matSrc = GX_SRC_REG;
    c.colorChannels[0].ambSrc = GX_SRC_REG;
    c.colorChannels[0].diffFn = GX_DF_CLAMP;
    c.colorChannels[0].attnFn = GX_AF_NONE;
    c.colorChannels[0].lightingEnabled = true;
    c.colorChannels[1].matSrc = GX_SRC_REG;
    c.tcgs[0].type = GX_TG_MTX2x4;
    c.tcgs[0].src = GX_TG_TEX0;
    auto &s0 = c.tevStages[0];
    s0.colorPass = {GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO};
    s0.alphaPass = {GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO};
    s0.texCoordId = GX_TEXCOORD0;
    s0.texMapId = GX_TEXMAP0;
    s0.channelId = GX_COLOR0A0;
    auto &s1 = c.tevStages[1];
    s1.colorPass = {GX_CC_CPREV, GX_CC_KONST, GX_CC_A2, GX_CC_ZERO};
    s1.alphaPass = {GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV};
    s1.kcSel = GX_TEV_KCSEL_K0;
    s1.channelId = GX_COLOR_NULL;
    c.tevStageCount = 2;
    c.alphaCompare.comp0 = GX_GREATER;
    c.alphaCompare.ref0 = 0;
    c.alphaCompare.op = GX_AOP_AND;
    c.alphaCompare.comp1 = GX_ALWAYS;
    c.alphaCompare.ref1 = 0;
    c.fogType = GX_FOG_PERSP_LIN;
    return c;
}

// normal_attachment: the colour attachment index of the render target's normal buffer, or UINT32_MAX for none
// (as aurora's build_shader passes it).
bool write(const std::string &dir, const char *name, const ShaderConfig &config, uint32_t normal_attachment = UINT32_MAX)
{
    const std::string source = build_shader_source(config, DstAlphaMode::None, normal_attachment);
    const std::string path = dir + "/" + name + ".wgsl";
    FILE *f = std::fopen(path.c_str(), "w");
    if (f == nullptr)
        return false;
    std::fwrite(source.data(), 1, source.size(), f);
    std::fclose(f);
    std::printf("%s: %zu bytes of WGSL\n", path.c_str(), source.size());
    return !source.empty();
}
} // namespace

int main(int argc, char **argv)
{
    if (argc != 2)
    {
        std::fprintf(stderr, "usage: aurora-shader-dump <output dir>\n");
        return 2;
    }
    const std::string dir = argv[1];
    bool ok = write(dir, "gx_vertex_colour", vertex_colour());
    ok = write(dir, "gx_textured_modulate", textured_modulate()) && ok;
    ok = write(dir, "gx_lit_two_stage_fog", lit_two_stage_fog()) && ok;
    // With a normal target at attachment 1. Unlit on purpose: aurora (4613fc6, lib/gx/shader.cpp ~1207 vs ~1879)
    // outputs mv_nrm from the vertex stage only when lighting is off, but reads it in the fragment stage whenever a
    // normal target exists, so lit + normal target gives WGSL that does not compile. Recorded in docs/ARCHITECTURE.md.
    ShaderConfig unlit_normals = lit_two_stage_fog();
    unlit_normals.colorChannels[0].lightingEnabled = false;
    unlit_normals.colorChannels[0].diffFn = GX_DF_NONE;
    ok = write(dir, "gx_unlit_normal_target", unlit_normals, 1) && ok;
    return ok ? 0 : 1;
}

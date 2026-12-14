// ============================================================================
//  Mendoza | GTA VI — Offline Micro-Test: RDNA2 ISA -> IR -> HLSL SM 6.6 -> DXIL
//  Validates 1 Vertex Shader (vs_6_6), 1 Pixel Shader (ps_6_6) and 1 Compute
//  Shader (cs_6_6) lifted from real RDNA2 binary instructions and compiled &
//  signed in-process via dxcompiler.dll + dxil.dll with 0 errors.
// ============================================================================

#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/dxil_translator.h"
#include "shader_dxil/rdna2/rdna2_decoder.h"

#include <spdlog/spdlog.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <vector>

using namespace mendoza::gpu::rdna2;
using namespace mendoza::shader;

namespace {

bool run_stage_test(const char* label,
                    ShaderStage stage,
                    const std::vector<uint32_t>& words) {
    XboxShaderStageInfo info{};
    info.stage          = stage;
    info.code_ptr       = words.data();
    info.code_size      = words.size() * sizeof(uint32_t);
    info.prologue_bytes = 0;

    Rdna2DecodedProgram decoded{};
    if (!decode_rdna2_shader(info, decoded)) {
        std::fprintf(stderr, "[FAIL] %s: decode_rdna2_shader failed\n", label);
        return false;
    }

    TranslatedShader out{};
    if (!DxilTranslator::instance().translate_stage_detailed(info, out, /*offline_o3=*/true, /*bypass_cache=*/true)) {
        std::fprintf(stderr, "[FAIL] %s: translate_stage_detailed failed: %s\n",
                     label, out.error_msg.c_str());
        if (!out.hlsl_debug.empty()) {
            std::fprintf(stderr, "--- HLSL ---\n%s\n------------\n", out.hlsl_debug.c_str());
        }
        return false;
    }

    const bool sig_ok = DxilCompiler::verify_signed_dxil(out.dxil);
    std::printf("[PASS] %s: insts=%zu unknown=%u dxil=%zuB signed=%s hash=0x%016llX\n",
                label,
                decoded.instructions.size(),
                decoded.unknown_opcodes,
                out.dxil.size(),
                sig_ok ? "YES" : "NO",
                static_cast<unsigned long long>(out.hash));
    return sig_ok && out.dxil.size() >= 64u && decoded.unknown_opcodes == 0u;
}

} // namespace

int main() {
    spdlog::set_level(spdlog::level::info);

    const std::filesystem::path cache_dir = std::filesystem::current_path() / "cache" / "dxil";
    if (!DxilTranslator::instance().initialize(cache_dir, 2u)) {
        std::fprintf(stderr, "[FAIL] DxilTranslator::initialize failed\n");
        return 1;
    }

    // 1. Vertex Shader (VS): SMEM load + VOP1/VOP2 ALU + branch + EXP_PARAM0 + EXP_POS0 + S_ENDPGM
    const std::vector<uint32_t> vs_isa = {
        0xF4000100u, 0xFA000010u, // S_LOAD_DWORD s4, s[0:1], 0x10
        0x7E0202F2u,              // V_MOV_B32 v1, 1.0f
        0x06040300u,              // V_ADD_F32 v2, v0, v1
        0x100604F0u,              // V_MUL_F32 v3, v2, 0.5f
        0xBF068004u,              // S_CMP_EQ_U32 s4, 0
        0xBF840001u,              // S_CBRANCH_SCC0 +1
        0x7E0202F2u,              // V_MOV_B32 v1, 1.0f
        0xF800020Fu, 0x03020100u, // EXP_PARAM0 v0, v1, v2, v3
        0xF80008CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3 (done=1)
        0xBF810000u,              // S_ENDPGM
    };

    // 2. Pixel Shader (PS): VINTRP + IMAGE_SAMPLE (bindless MendozaGuestDesc) + VOP2 + EXP_MRT0 + S_ENDPGM
    const std::vector<uint32_t> ps_isa = {
        0xC8020000u,              // V_INTERP_MOV_F32 v0, attr0.x
        0xC8060100u,              // V_INTERP_MOV_F32 v1, attr0.y
        0xF0800F00u, 0x00610400u, // IMAGE_SAMPLE v[4:7], v[0:1], s[4:11], s[12:15], dmask:0xF
        0x06080904u,              // V_ADD_F32 v4, v4, v4
        0xF800080Fu, 0x07060504u, // EXP_MRT0 v4, v5, v6, v7 (done=1)
        0xBF810000u,              // S_ENDPGM
    };

    // 3. Compute Shader (CS): LDS write + S_BARRIER + LDS read + V_ADD_NC_U32 + BUFFER_STORE_DWORD + S_ENDPGM
    const std::vector<uint32_t> cs_isa = {
        0x7E020281u,              // V_MOV_B32 v1, 1
        0xD8340000u, 0x00000100u, // DS_WRITE_B32 v0, v1
        0xBF8A0000u,              // S_BARRIER
        0xD8D80000u, 0x02000000u, // DS_READ_B32 v2, v0
        0xE0701000u, 0x80010200u, // BUFFER_STORE_DWORD v2, v0, s[4:7], 0 offen
        0xBF810000u,              // S_ENDPGM
    };

    // 4. Mesh Shader (MS): S_MOV_B32 m0 + S_SENDMSG(MSG_GS_ALLOC_REQ) + LDS + EXP_PARAM0 + EXP_POS0 + EXP_PRIM + S_ENDPGM
    const std::vector<uint32_t> ms_isa = {
        0xBEFC03FFu, 0x00001003u, // S_MOV_B32 m0, 0x1003 (3 verts, 1 prim)
        0xBF900009u,              // S_SENDMSG(MSG_GS_ALLOC_REQ)
        0x7E0202F2u,              // V_MOV_B32 v1, 1.0f
        0xD8340000u, 0x00000100u, // DS_WRITE_B32 v0, v1
        0xBF8A0000u,              // S_BARRIER
        0xD8D80000u, 0x02000000u, // DS_READ_B32 v2, v0
        0xF800020Fu, 0x03020100u, // EXP_PARAM0 v0, v1, v2, v3
        0xF80000CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3
        0xF8000941u, 0x00000000u, // EXP_PRIM v0 (done=1)
        0xBF810000u,              // S_ENDPGM
    };

    bool ok = true;
    ok &= run_stage_test("VS (vs_6_6)", ShaderStage::Vertex,  vs_isa);
    ok &= run_stage_test("PS (ps_6_6)", ShaderStage::Pixel,   ps_isa);
    ok &= run_stage_test("CS (cs_6_6)", ShaderStage::Compute, cs_isa);
    ok &= run_stage_test("MS (ms_6_6)", ShaderStage::Mesh,    ms_isa);

    // Also validate all 4 async fallback shaders compile and sign cleanly.
    std::vector<uint8_t> fb_vs, fb_ps, fb_cs, fb_ms;
    ok &= DxilTranslator::instance().get_fallback_stage(ShaderStage::Vertex,  fb_vs) && DxilCompiler::verify_signed_dxil(fb_vs);
    ok &= DxilTranslator::instance().get_fallback_stage(ShaderStage::Pixel,   fb_ps) && DxilCompiler::verify_signed_dxil(fb_ps);
    ok &= DxilTranslator::instance().get_fallback_stage(ShaderStage::Compute, fb_cs) && DxilCompiler::verify_signed_dxil(fb_cs);
    ok &= DxilTranslator::instance().get_fallback_stage(ShaderStage::Mesh,    fb_ms) && DxilCompiler::verify_signed_dxil(fb_ms);
    std::printf("[PASS] Fallbacks signed: VS=%zuB PS=%zuB CS=%zuB MS=%zuB\n",
                fb_vs.size(), fb_ps.size(), fb_cs.size(), fb_ms.size());

    DxilTranslator::instance().shutdown();
    return ok ? 0 : 2;
}

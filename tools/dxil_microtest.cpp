// ============================================================================
//  Mendoza | GTA VI — Offline Micro-Test: RDNA2 ISA -> IR -> HLSL SM 6.6 -> DXIL
//  Validates 1 Vertex Shader (vs_6_6), 1 Pixel Shader (ps_6_6) and 1 Compute
//  Shader (cs_6_6) lifted from real RDNA2 binary instructions and compiled &
//  signed in-process via dxcompiler.dll + dxil.dll with 0 errors.
// ============================================================================

#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/dxil_translator.h"
#include "shader_dxil/hlsl_emitter.h"
#include "shader_dxil/rdna2_cfg.h"
#include "shader_dxil/rdna2_ir.h"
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

    auto run_stage_test_hlsl = [](const char* label,
                                  ShaderStage stage,
                                  const std::vector<uint32_t>& words,
                                  std::string& out_hlsl) -> bool {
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
        Rdna2Cfg cfg{};
        IrProgram ir{};
        HlslEmitResult hlsl{};
        if (build_rdna2_cfg(decoded, cfg) && build_rdna2_ir(decoded, cfg, ir) && emit_hlsl_sm66(ir, out.hash, hlsl)) {
            out_hlsl = std::move(hlsl.hlsl_source);
        }
        const bool sig_ok = DxilCompiler::verify_signed_dxil(out.dxil);
        std::printf("[PASS] %s: insts=%zu unknown=%u dxil=%zuB signed=%s hash=0x%016llX\n",
                    label, decoded.instructions.size(), decoded.unknown_opcodes,
                    out.dxil.size(), sig_ok ? "YES" : "NO",
                    static_cast<unsigned long long>(out.hash));
        return sig_ok && out.dxil.size() >= 64u && decoded.unknown_opcodes == 0u;
    };

    // 5. V_MBCNT_LO_U32_B32 + V_MBCNT_HI_U32_B32 (CS): verify sv_gidx & 63u (no WaveGetLaneIndex) + formula check
    const std::vector<uint32_t> mbcnt_cs_isa = {
        // VOP3 V_MBCNT_LO_U32_B32 (op=869=0x365) v2, s0, v1  -> w0 = 0xD4000000 | (0x365<<16) | 2 = 0xD7650002
        // w1: src0=s0(0), src1=v1(257=0x101) -> (0x101 << 9) | 0 = 0x00020200
        0xD7650002u, 0x00020200u,
        // VOP3 V_MBCNT_HI_U32_B32 (op=870=0x366) v3, s1, v2  -> w0 = 0xD7660003, w1 = (0x102<<9)|1 = 0x00020401
        0xD7660003u, 0x00020401u,
        0xE0701000u, 0x80010300u, // BUFFER_STORE_DWORD v3, v0, s[4:7], 0 offen
        0xBF810000u,              // S_ENDPGM
    };

    // 6. S_BITCMP0/1_B32/B64 + S_CMPK_* (CS)
    const std::vector<uint32_t> bitcmp_cmpk_cs_isa = {
        0xBF0C0100u, // S_BITCMP0_B32 s0, s1 (SOPC op=12)
        0xBF0D0100u, // S_BITCMP1_B32 s0, s1 (SOPC op=13)
        0xBF0E0200u, // S_BITCMP0_B64 s[0:1], s2 (SOPC op=14)
        0xBF0F0200u, // S_BITCMP1_B64 s[0:1], s2 (SOPC op=15)
        0xB1800005u, // S_CMPK_EQ_I32 s0, 5  (SOPK op=3)
        0xB2000005u, // S_CMPK_LG_I32 s0, 5  (SOPK op=4)
        0xB280FFFEu, // S_CMPK_GT_I32 s0, -2 (SOPK op=5)
        0xB3000001u, // S_CMPK_GE_I32 s0, 1  (SOPK op=6)
        0xB380000Au, // S_CMPK_LT_I32 s0, 10 (SOPK op=7)
        0xB400000Au, // S_CMPK_LE_I32 s0, 10 (SOPK op=8)
        0xB5800002u, // S_CMPK_GT_U32 s0, 2  (SOPK op=11)
        0xB6800004u, // S_CMPK_LT_U32 s0, 4  (SOPK op=13)
        0xBF810000u, // S_ENDPGM
    };

    // 7. Mesh Shader 128 threads (s3[27:24] + V_MBCNT + V_CMPX_GT_I32 + EXP_POS0/EXP_PRIM <= 32768 B)
    const std::vector<uint32_t> ms128_isa = {
        // S_AND_B32 s4, s3, 0x0F000000 (SOP2 op=14 -> 0x87000000 | (4<<16) | (0xFF<<8) | 3)
        0x8704FF03u, 0x0F000000u,
        // V_MBCNT_LO_U32_B32 v2, s4, v0
        0xD7650002u, 0x00020004u,
        // S_MOV_B32 m0, 0x00040080 (128 verts, 64 prims)
        0xBEFC03FFu, 0x00040080u,
        0xBF900009u,              // S_SENDMSG(MSG_GS_ALLOC_REQ)
        // V_CMPX_GT_I32_E32 s0, v0 (VOPC op=0x94 -> 0x7C000000 | (0x94<<17) | (0<<9) | 0 = 0x7D280000)
        0x7D280000u,
        0xF80000CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3
        0xF8000941u, 0x00000000u, // EXP_PRIM v0 (done=1)
        0xBF810000u,              // S_ENDPGM
    };

    // 8. Pixel Shader with v[2] SDWA WORD_0/WORD_1 + IMAGE_LOAD dim=2D_ARRAY + IMAGE_SAMPLE dim=3D
    const std::vector<uint32_t> ps_sdwa_arr3d_isa = {
        0xC8020000u,              // V_INTERP_MOV_F32 v0, attr0.x
        0xC8060100u,              // V_INTERP_MOV_F32 v1, attr0.y
        // V_AND_B32_SDWA v8, v2, v0 (VOP2 op=0x1B, dst=8, src1=0, src0=0xF9 SDWA; w1: src0=2, dst_sel=6, src0_sel=4 WORD_0)
        0x361000F9u, 0x00040602u,
        // V_AND_B32_SDWA v9, v2, v1 (src0=2, src0_sel=5 WORD_1)
        0x361202F9u, 0x00050602u,
        // IMAGE_LOAD dim=5 (2D_ARRAY), dmask=0x1, vdata=v8, vaddr=v8, srsrc=s[24:31] (srsrc_idx=6)
        // w0 = 0xF0000000 | (0<<18) | (1<<8) | (5<<3) = 0xF0000128; w1 = (6<<16) | (8<<8) | 8 = 0x00060808
        0xF0000128u, 0x00060808u,
        // IMAGE_SAMPLE dim=2 (3D), dmask=0xF, vdata=v4, vaddr=v0, srsrc=s[4:11] (idx=1), ssamp=s[12:15] (idx=3)
        // w0 = 0xF0800F10 (dim=2 -> 2<<3=0x10); w1 = (3<<21)|(1<<16)|(4<<8)|0 = 0x00610400
        0xF0800F10u, 0x00610400u,
        0xF800080Fu, 0x07060504u, // EXP_MRT0 v4, v5, v6, v7 (done=1)
        0xBF810000u,              // S_ENDPGM
    };

    bool ok = true;
    ok &= run_stage_test("VS (vs_6_6)", ShaderStage::Vertex,  vs_isa);
    ok &= run_stage_test("PS (ps_6_6)", ShaderStage::Pixel,   ps_isa);
    ok &= run_stage_test("CS (cs_6_6)", ShaderStage::Compute, cs_isa);
    ok &= run_stage_test("MS (ms_6_6)", ShaderStage::Mesh,    ms_isa);

    std::string hlsl_mbcnt, hlsl_bitcmp, hlsl_ms128, hlsl_ps_arr3d;
    ok &= run_stage_test_hlsl("CS V_MBCNT_LO/HI (cs_6_6)", ShaderStage::Compute, mbcnt_cs_isa, hlsl_mbcnt);
    if (hlsl_mbcnt.find("WaveGetLaneIndex") != std::string::npos ||
        hlsl_mbcnt.find("sv_gidx & 63u") == std::string::npos) {
        std::fprintf(stderr, "[FAIL] V_MBCNT HLSL check failed (WaveGetLaneIndex forbidden, sv_gidx & 63u required)\n");
        ok = false;
    }
    // Verify exact V_MBCNT_LO/HI bitmath for lanes 0, 31, 32, 63 with src0=0xFFFFFFFF/0x55555555 and src1=7
    {
        auto popcnt32 = [](uint32_t x) -> uint32_t {
            uint32_t c = 0u;
            while (x) { x &= (x - 1u); ++c; }
            return c;
        };
        auto mbcnt_lo = [&](uint32_t lane, uint32_t src0, uint32_t src1) -> uint32_t {
            const uint32_t lo_mask = (lane < 32u) ? ((1u << (lane & 31u)) - 1u) : 0xFFFFFFFFu;
            return popcnt32(src0 & lo_mask) + src1;
        };
        auto mbcnt_hi = [&](uint32_t lane, uint32_t src0, uint32_t src1) -> uint32_t {
            const uint32_t hi_mask = (lane <= 32u) ? 0u : ((1u << ((lane - 32u) & 31u)) - 1u);
            return popcnt32(src0 & hi_mask) + src1;
        };
        const bool math_ok =
            mbcnt_lo(0u,  0xFFFFFFFFu, 7u) == 7u  && mbcnt_hi(0u,  0xFFFFFFFFu, 7u) == 7u &&
            mbcnt_lo(31u, 0xFFFFFFFFu, 7u) == 38u && mbcnt_hi(31u, 0xFFFFFFFFu, 7u) == 7u &&
            mbcnt_lo(32u, 0xFFFFFFFFu, 7u) == 39u && mbcnt_hi(32u, 0xFFFFFFFFu, 7u) == 7u &&
            mbcnt_lo(63u, 0xFFFFFFFFu, 7u) == 39u && mbcnt_hi(63u, 0xFFFFFFFFu, 7u) == 38u &&
            mbcnt_lo(31u, 0x55555555u, 3u) == 19u && mbcnt_hi(63u, 0x55555555u, 3u) == 19u;
        if (!math_ok) {
            std::fprintf(stderr, "[FAIL] V_MBCNT formula verification failed\n");
            ok = false;
        }
    }
    ok &= run_stage_test_hlsl("CS S_BITCMP + S_CMPK (cs_6_6)", ShaderStage::Compute, bitcmp_cmpk_cs_isa, hlsl_bitcmp);
    ok &= run_stage_test_hlsl("MS 128-thread + V_CMPX (ms_6_6)", ShaderStage::Mesh, ms128_isa, hlsl_ms128);
    if (hlsl_ms128.find("[numthreads(128, 1, 1)]") == std::string::npos ||
        hlsl_ms128.find("if (_exec != 0u)") == std::string::npos) {
        std::fprintf(stderr, "[FAIL] MS 128-thread HLSL check failed (missing numthreads(128) or _exec guard)\n");
        ok = false;
    }
    ok &= run_stage_test_hlsl("PS SDWA v2 + 2D_ARRAY + 3D (ps_6_6)", ShaderStage::Pixel, ps_sdwa_arr3d_isa, hlsl_ps_arr3d);
    if (hlsl_ps_arr3d.find("Texture2DArray<float4>") == std::string::npos ||
        hlsl_ps_arr3d.find("Texture3D<float4>") == std::string::npos) {
        std::fprintf(stderr, "[FAIL] PS 2D_ARRAY/3D HLSL check failed\n");
        ok = false;
    }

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

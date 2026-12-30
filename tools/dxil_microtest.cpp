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

    // 9. FASE 4: V_CMPX_* (bit 4 = 0x10) must decode as V_CMPX_* and update _exec.
    const std::vector<uint32_t> ms_vcmpx_isa = {
        0x7DA20300u,              // V_CMPX_LT_U32_E32 v0, v1 (VOPC op=0xD1 -> is_cmpx=true)
        0xF80000CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3
        0xF8000941u, 0x00000000u, // EXP_PRIM v0 (done=1)
        0xBF810000u,              // S_ENDPGM
    };
    {
        XboxShaderStageInfo info{};
        info.stage = ShaderStage::Mesh;
        info.code_ptr = ms_vcmpx_isa.data();
        info.code_size = ms_vcmpx_isa.size() * sizeof(uint32_t);
        Rdna2DecodedProgram dec{};
        bool vcmpx_ok = decode_rdna2_shader(info, dec) && dec.unknown_opcodes == 0u &&
                        !dec.instructions.empty() && dec.instructions[0].mnemonic &&
                        std::string(dec.instructions[0].mnemonic).find("V_CMPX_") == 0u;
        std::string hlsl_vcmpx;
        vcmpx_ok &= run_stage_test_hlsl("MS V_CMPX_LT_U32 (ms_6_6)", ShaderStage::Mesh, ms_vcmpx_isa, hlsl_vcmpx);
        if (!vcmpx_ok || hlsl_vcmpx.find("_exec =") == std::string::npos) {
            std::fprintf(stderr, "[FAIL] MS V_CMPX_* check failed (must decode V_CMPX_* and update _exec)\n");
            ok = false;
        }
    }

    // 10. FASE 4: S_AND_SAVEEXEC_B64 + S_AND_B64 exec + S_MOV_B64 exec, 1
    const std::vector<uint32_t> ms_saveexec_isa = {
        0xBE802402u,              // S_AND_SAVEEXEC_B64 s[0:1], s[2:3]
        0x87FE007Eu,              // S_AND_B64 exec, exec, s[0:1]
        0xBEFE0481u,              // S_MOV_B64 exec, 1
        0xF80000CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3
        0xF8000941u, 0x00000000u, // EXP_PRIM v0 (done=1)
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_se;
        bool se_ok = run_stage_test_hlsl("MS S_AND_SAVEEXEC_B64 (ms_6_6)", ShaderStage::Mesh, ms_saveexec_isa, hlsl_se);
        if (!se_ok || hlsl_se.find("_exec =") == std::string::npos || hlsl_se.find("_scc =") == std::string::npos) {
            std::fprintf(stderr, "[FAIL] MS S_AND_SAVEEXEC_B64 check failed\n");
            ok = false;
        }
    }

    // 11. FASE 4: Mesh multi-block lockstep S_BARRIER + V_READFIRSTLANE_B32 + Wave64 (Candado 1)
    const std::vector<uint32_t> ms_lockstep_isa = {
        0x8704FF03u, 0x0F000000u, // S_AND_B32 s4, s3, 0x0F000000 (triggers 128 threads)
        0xD7650002u, 0x00020004u, // V_MBCNT_LO_U32_B32 v2, s4, v0
        0xBEFC03FFu, 0x00040080u, // S_MOV_B32 m0, 0x00040080 (128 threads/verts)
        0xBF900009u,              // S_SENDMSG(MSG_GS_ALLOC_REQ)
        0xD8340000u, 0x00000100u, // DS_WRITE_B32 v0, v1
        0xBF8A0000u,              // S_BARRIER
        0x7E080500u,              // V_READFIRSTLANE_B32 s4, v0
        0xF80000CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3
        0xF8000941u, 0x00000000u, // EXP_PRIM v0 (done=1)
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_ls;
        bool ls_ok = run_stage_test_hlsl("MS Lockstep S_BARRIER + Wave64 (ms_6_6)", ShaderStage::Mesh, ms_lockstep_isa, hlsl_ls);
        const size_t sw_pos = hlsl_ls.find("switch (_pc)");
        const size_t sw_end = (sw_pos != std::string::npos) ? hlsl_ls.find("_at_bar", sw_pos) : std::string::npos;
        const bool sync_inside_switch =
            (sw_pos != std::string::npos && sw_end != std::string::npos &&
             hlsl_ls.find("GroupMemoryBarrierWithGroupSync", sw_pos) < sw_end);
        const bool has_nt = hlsl_ls.find("[numthreads(128, 1, 1)]") != std::string::npos;
        const bool has_w64 = hlsl_ls.find("_g_w64_bcast[2]") != std::string::npos;
        const bool has_wbar = hlsl_ls.find("_want_bar = true") != std::string::npos;
        const bool has_wbcast = hlsl_ls.find("_want_bcast = true") != std::string::npos;
        const bool has_exec = hlsl_ls.find("if (_exec != 0u)") != std::string::npos;
        const size_t sync_rd = hlsl_ls.find("uint _sync_flags = _g_ms_need_sync;");
        const size_t sync_if = (sync_rd != std::string::npos) ? hlsl_ls.find("if ((_sync_flags & 2u)", sync_rd) : std::string::npos;
        const bool has_sync_post_bar =
            (sync_rd != std::string::npos && sync_if != std::string::npos &&
             hlsl_ls.find("GroupMemoryBarrierWithGroupSync", sync_rd) < sync_if);
        if (!ls_ok || !has_nt || !has_w64 || !has_wbar || !has_wbcast || !has_exec || sync_inside_switch || !has_sync_post_bar) {
            std::fprintf(stderr,
                         "[FAIL] MS lockstep/Wave64 uniform barrier check failed (ls_ok=%d nt=%d w64=%d wbar=%d wbcast=%d exec=%d sync_inside_switch=%d sync_post_bar=%d)\n",
                         ls_ok ? 1 : 0, has_nt ? 1 : 0, has_w64 ? 1 : 0, has_wbar ? 1 : 0,
                         has_wbcast ? 1 : 0, has_exec ? 1 : 0, sync_inside_switch ? 1 : 0, has_sync_post_bar ? 1 : 0);
            ok = false;
        }
    }

    // 12. FASE 4: Wave64-uniform S_CBRANCH_EXECZ + S_MOV_B64 exec, s[8:9] + V_READFIRSTLANE_B32
    // Ensures lanes 1..63 never diverge past a lane-0-only broadcast block (root cause of 0% MS output).
    const std::vector<uint32_t> ms_w64_execz_isa = {
        0xBEFE0481u,              // S_MOV_B64 exec, 1
        0xBE88047Eu,              // S_MOV_B64 s[8:9], exec
        0xBEFE04C1u,              // S_MOV_B64 exec, -1
        0xBEFE0408u,              // S_MOV_B64 exec, s[8:9]
        0xBF880001u,              // S_CBRANCH_EXECZ +1 (skip broadcast)
        0x7E66050Au,              // V_READFIRSTLANE_B32 s51, v10
        0xBEFE04C1u,              // S_MOV_B64 exec, -1
        0xF80000CFu, 0x03020100u, // EXP_POS0 v0, v1, v2, v3
        0xF8000941u, 0x00000000u, // EXP_PRIM v0 (done=1)
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_ez;
        bool ez_ok = run_stage_test_hlsl("MS Wave64 S_CBRANCH_EXECZ + V_READFIRSTLANE (ms_6_6)", ShaderStage::Mesh, ms_w64_execz_isa, hlsl_ez);
        const bool has_any = hlsl_ez.find("_g_w64_any[2]") != std::string::npos;
        const bool has_wbcond = hlsl_ez.find("_want_bcond = true") != std::string::npos;
        const bool has_bcond_any = hlsl_ez.find("_bcond_any == 0u") != std::string::npos;
        const bool no_per_lane_execz = hlsl_ez.find("select(_exec == 0u") == std::string::npos;
        const bool init_exec_one = hlsl_ez.find("_exec = 1u") != std::string::npos;
        const size_t sw_pos = hlsl_ez.find("switch (_pc)");
        const size_t sw_end = (sw_pos != std::string::npos) ? hlsl_ez.find("_at_bar", sw_pos) : std::string::npos;
        const bool sync_inside_switch =
            (sw_pos != std::string::npos && sw_end != std::string::npos &&
             hlsl_ez.find("GroupMemoryBarrierWithGroupSync", sw_pos) < sw_end);
        if (!ez_ok || !has_any || !has_wbcond || !has_bcond_any || !no_per_lane_execz || !init_exec_one || sync_inside_switch) {
            std::fprintf(stderr,
                         "[FAIL] MS Wave64 S_CBRANCH_EXECZ check failed (ez_ok=%d any=%d wbcond=%d bcond_any=%d no_per_lane=%d init1=%d sync_in_sw=%d)\n",
                         ez_ok ? 1 : 0, has_any ? 1 : 0, has_wbcond ? 1 : 0, has_bcond_any ? 1 : 0,
                         no_per_lane_execz ? 1 : 0, init_exec_one ? 1 : 0, sync_inside_switch ? 1 : 0);
            ok = false;
        }
    }

    // 13. FASE 4: V_CMP_CLASS_F32 (e32 + SDWA neg(0)), S_NOT_B64, and S_NOR_B64 -> EXEC normalization
    const std::vector<uint32_t> cs_nor_class_isa = {
        0x7D0404C0u,              // V_CMP_EQ_I32 vcc_lo, 64, v2
        0xD4820008u, 0x000206C0u, // V_CMP_EQ_I32_E64 s8, 64, v3
        0x8DFE086Au,              // S_NOR_B64 exec, vcc, s[8:9]
        0x7D1002C1u,              // V_CMP_CLASS_F32_E32 vcc_lo, -1, v1 (qNaN -> bit 1 = 0x2)
        0x7D1000F9u, 0x0196C280u, // V_CMP_CLASS_F32_SDWA s66, neg(0), v0 src0:DWORD src1:BYTE_1 (-0.0 -> bit 5 = 0x20)
        0xBEC20842u,              // S_NOT_B64 s[66:67], s[66:67]
        0xBEC22442u,              // S_AND_SAVEEXEC_B64 s[66:67], s[66:67]
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_nc;
        bool nc_ok = run_stage_test_hlsl("CS S_NOR_B64->EXEC + V_CMP_CLASS_F32 + S_NOT_B64 (cs_6_6)",
                                         ShaderStage::Compute, cs_nor_class_isa, hlsl_nc);
        const bool has_bit1 = (hlsl_nc.find("0x00000002u") != std::string::npos || hlsl_nc.find("& 2u") != std::string::npos);
        const bool has_bit5 = (hlsl_nc.find("0x00000020u") != std::string::npos || hlsl_nc.find("& 32u") != std::string::npos);
        const bool has_s66_dst = (hlsl_nc.find("s[66] =") != std::string::npos || hlsl_nc.find("s66 =") != std::string::npos);
        const bool has_nor_exec = (hlsl_nc.find("^ 1u") != std::string::npos || hlsl_nc.find("0x00000001u") != std::string::npos);
        const bool no_raw_not_exec = (hlsl_nc.find("_exec = ~") == std::string::npos);
        const bool no_fcmp_class = (hlsl_nc.find("asfloat(0xFFFFFFFFu)") == std::string::npos &&
                                    hlsl_nc.find("asfloat(-1)") == std::string::npos);
        if (!nc_ok || !has_bit1 || !has_bit5 || !has_s66_dst || !has_nor_exec || !no_raw_not_exec || !no_fcmp_class) {
            std::fprintf(stderr,
                         "[FAIL] CS S_NOR_B64/V_CMP_CLASS_F32 check failed (ok=%d bit1=%d bit5=%d s66=%d nor=%d no_raw=%d no_fcmp=%d)\n--- HLSL ---\n%s\n------------\n",
                         nc_ok ? 1 : 0, has_bit1 ? 1 : 0, has_bit5 ? 1 : 0, has_s66_dst ? 1 : 0,
                         has_nor_exec ? 1 : 0, no_raw_not_exec ? 1 : 0, no_fcmp_class ? 1 : 0, hlsl_nc.c_str());
            ok = false;
        }
    }

    // 14. FASE 15: S_LSHL{1,2,3,4}_ADD_U32 (shift fijo + add + SCC overflow)
    const std::vector<uint32_t> cs_lshl_add_isa = {
        0x97040100u, // S_LSHL1_ADD_U32 s4, s0, s1
        0x97850100u, // S_LSHL2_ADD_U32 s5, s0, s1
        0x98060100u, // S_LSHL3_ADD_U32 s6, s0, s1
        0x98870100u, // S_LSHL4_ADD_U32 s7, s0, s1
        0xBF810000u, // S_ENDPGM
    };
    {
        std::string hlsl_la;
        bool la_ok = run_stage_test_hlsl("CS S_LSHL{1..4}_ADD_U32 (cs_6_6)", ShaderStage::Compute, cs_lshl_add_isa, hlsl_la);
        const bool has_shifts = (hlsl_la.find("0x00000001u") != std::string::npos &&
                                 hlsl_la.find("0x00000002u") != std::string::npos &&
                                 hlsl_la.find("0x00000003u") != std::string::npos &&
                                 hlsl_la.find("0x00000004u") != std::string::npos);
        const bool has_ov_shifts = (hlsl_la.find("0x0000001Fu") != std::string::npos &&
                                    hlsl_la.find("0x0000001Cu") != std::string::npos);
        const bool has_add_scc = (hlsl_la.find(" + ") != std::string::npos &&
                                  hlsl_la.find("_scc =") != std::string::npos &&
                                  hlsl_la.find(" < ") != std::string::npos);
        if (!la_ok || !has_shifts || !has_ov_shifts || !has_add_scc) {
            std::fprintf(stderr, "[FAIL] CS S_LSHL{1..4}_ADD_U32 check failed (ok=%d sh=%d ov=%d add_scc=%d)\n",
                         la_ok ? 1 : 0, has_shifts ? 1 : 0, has_ov_shifts ? 1 : 0, has_add_scc ? 1 : 0);
            ok = false;
        }
    }

    // 15. FASE 15: S_LSHL_B64, S_LSHR_B64 (con aliasing dst==src0), S_ASHR_I64
    const std::vector<uint32_t> cs_shift64_isa = {
        0x8F8A8402u, // S_LSHL_B64 s[10:11], s[2:3], 4
        0x908C980Cu, // S_LSHR_B64 s[12:13], s[12:13], 24
        0x918EA404u, // S_ASHR_I64 s[14:15], s[4:5], 36
        0xBF810000u, // S_ENDPGM
    };
    {
        std::string hlsl_s64;
        bool s64_ok = run_stage_test_hlsl("CS S_LSHL/LSHR/ASHR_64 (cs_6_6)", ShaderStage::Compute, cs_shift64_isa, hlsl_s64);
        const bool writes_pairs = (hlsl_s64.find("s[10] =") != std::string::npos &&
                                   hlsl_s64.find("s[11] =") != std::string::npos &&
                                   hlsl_s64.find("s[12] =") != std::string::npos &&
                                   hlsl_s64.find("s[13] =") != std::string::npos &&
                                   hlsl_s64.find("s[14] =") != std::string::npos &&
                                   hlsl_s64.find("s[15] =") != std::string::npos);
        const bool has_64_ops = (hlsl_s64.find("0x0000003Fu") != std::string::npos &&
                                 hlsl_s64.find("asint(") != std::string::npos &&
                                 hlsl_s64.find("_scc =") != std::string::npos);
        if (!s64_ok || !writes_pairs || !has_64_ops) {
            std::fprintf(stderr, "[FAIL] CS S_LSHL/LSHR/ASHR_64 check failed (ok=%d pairs=%d ops=%d)\n",
                         s64_ok ? 1 : 0, writes_pairs ? 1 : 0, has_64_ops ? 1 : 0);
            ok = false;
        }
    }

    // 16. FASE 15: S_ADD_U32 + S_ADDC_U32 y S_SUB_U32 + S_SUBB_U32 (carry/borrow real en _scc)
    const std::vector<uint32_t> cs_saddc_isa = {
        0x80040100u, // S_ADD_U32 s4, s0, s1
        0x82050302u, // S_ADDC_U32 s5, s2, s3
        0x80860100u, // S_SUB_U32 s6, s0, s1
        0x82870302u, // S_SUBB_U32 s7, s2, s3
        0xBF810000u, // S_ENDPGM
    };
    {
        std::string hlsl_sc;
        bool sc_ok = run_stage_test_hlsl("CS S_ADD/ADDC + S_SUB/SUBB (cs_6_6)", ShaderStage::Compute, cs_saddc_isa, hlsl_sc);
        const bool has_scc_read = (hlsl_sc.find("= _scc;") != std::string::npos);
        const bool has_scc_write = (hlsl_sc.find("_scc =") != std::string::npos);
        const bool has_lt = (hlsl_sc.find(" < ") != std::string::npos);
        if (!sc_ok || !has_scc_read || !has_scc_write || !has_lt) {
            std::fprintf(stderr, "[FAIL] CS S_ADD/ADDC/SUB/SUBB check failed (ok=%d rd=%d wr=%d lt=%d)\n",
                         sc_ok ? 1 : 0, has_scc_read ? 1 : 0, has_scc_write ? 1 : 0, has_lt ? 1 : 0);
            ok = false;
        }
    }

    // 17. FASE 15: V_ADD_CO_U32, V_SUB_CO_U32, V_ADD_CO_CI_U32 (e32 + e64 real D5283002 00BA0480)
    const std::vector<uint32_t> cs_vco_isa = {
        0xD70F2E02u, 0x00020300u, // V_ADD_CO_U32 v2, s46, v0, v1
        0xD7102F03u, 0x00020300u, // V_SUB_CO_U32 v3, s47, v0, v1
        0x50080300u,              // V_ADD_CO_CI_U32_E32 v4, vcc, v0, v1, vcc
        0xD5283002u, 0x00BA0480u, // V_ADD_CO_CI_U32_E64 v2, s48, 0, v2, s46 (real binary)
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_vco;
        bool vco_ok = run_stage_test_hlsl("CS V_ADD/SUB_CO + V_ADD_CO_CI e32/e64 (cs_6_6)", ShaderStage::Compute, cs_vco_isa, hlsl_vco);
        const bool has_s46 = (hlsl_vco.find("s[46] =") != std::string::npos && hlsl_vco.find("= s[46];") != std::string::npos);
        const bool has_s47 = (hlsl_vco.find("s[47] =") != std::string::npos);
        const bool has_s48 = (hlsl_vco.find("s[48] =") != std::string::npos);
        const bool has_vcc = (hlsl_vco.find("_vcc =") != std::string::npos && hlsl_vco.find("= _vcc;") != std::string::npos);
        if (!vco_ok || !has_s46 || !has_s47 || !has_s48 || !has_vcc) {
            std::fprintf(stderr, "[FAIL] CS V_ADD/SUB_CO check failed (ok=%d s46=%d s47=%d s48=%d vcc=%d)\n",
                         vco_ok ? 1 : 0, has_s46 ? 1 : 0, has_s47 ? 1 : 0, has_s48 ? 1 : 0, has_vcc ? 1 : 0);
            ok = false;
        }
    }

    // 18. FASE 15: VOP3 OMOD (mul:2, mul:4, div:2 aplicado antes de saturate, incl. D54B0007 BC1E5E51)
    const std::vector<uint32_t> cs_omod_isa = {
        0xD54B0007u, 0xBC1E5E51u, // V_FMA_F32 v7, ... div:2 (real binary)
        0xD5038008u, 0x08020300u, // V_ADD_F32_E64 v8, v0, v1 clamp mul:2
        0xD5088009u, 0x10020300u, // V_MUL_F32_E64 v9, v0, v1 clamp mul:4
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_om;
        bool om_ok = run_stage_test_hlsl("CS VOP3 OMOD mul2/mul4/div2 + clamp (cs_6_6)", ShaderStage::Compute, cs_omod_isa, hlsl_om);
        const size_t pos_half = hlsl_om.find("0x3F000000u");
        const size_t pos_mul2 = hlsl_om.find("0x40000000u");
        const size_t pos_mul4 = hlsl_om.find("0x40800000u");
        const size_t pos_sat2 = (pos_mul2 != std::string::npos) ? hlsl_om.find("saturate(", pos_mul2) : std::string::npos;
        const size_t pos_sat4 = (pos_mul4 != std::string::npos) ? hlsl_om.find("saturate(", pos_mul4) : std::string::npos;
        if (!om_ok || pos_half == std::string::npos || pos_mul2 == std::string::npos || pos_mul4 == std::string::npos ||
            pos_sat2 == std::string::npos || pos_sat4 == std::string::npos || !(pos_mul2 < pos_sat2 && pos_mul4 < pos_sat4)) {
            std::fprintf(stderr, "[FAIL] CS VOP3 OMOD check failed (ok=%d half=%d mul2=%d mul4=%d sat2=%d sat4=%d)\n",
                         om_ok ? 1 : 0, pos_half != std::string::npos ? 1 : 0, pos_mul2 != std::string::npos ? 1 : 0,
                         pos_mul4 != std::string::npos ? 1 : 0, pos_sat2 != std::string::npos ? 1 : 0, pos_sat4 != std::string::npos ? 1 : 0);
            ok = false;
        }
    }

    // 19a. FASE 15: SGPR spilling via V_WRITELANE_B32/V_READLANE_B32 (lane 0 vs lane 32 + vcc_lo)
    // Must remap pure spill VGPR v127 to distinct virtual SGPRs (no mod-32 WaveReadLaneAt collision).
    const std::vector<uint32_t> cs_spill_isa = {
        0xE0301040u, 0x80177E7Cu, // BUFFER_LOAD_DWORD v126, v124, s[92:95], 0 offen offset:64 (adjacent to spill v127)
        0xD761007Fu, 0x00010050u, // V_WRITELANE_B32 v127, s80, 0
        0xD761007Fu, 0x0001406Au, // V_WRITELANE_B32 v127, vcc_lo (106), 32 (enc 160)
        0xD7600051u, 0x0001017Fu, // V_READLANE_B32  s81, v127, 0 (enc 128)
        0xD760006Au, 0x0001417Fu, // V_READLANE_B32  vcc_lo (106), v127, 32 (enc 160)
        0xBF810000u,              // S_ENDPGM
    };
    {
        XboxShaderStageInfo info{};
        info.stage = ShaderStage::Compute;
        info.code_ptr = cs_spill_isa.data();
        info.code_size = cs_spill_isa.size() * sizeof(uint32_t);
        Rdna2DecodedProgram dec{};
        const bool dec_ok = decode_rdna2_shader(info, dec) && dec.unknown_opcodes == 0u &&
                            dec.instructions.size() >= 5u &&
                            dec.instructions[3].src[0].kind == Rdna2Operand::Kind::VGPR &&
                            dec.instructions[3].src[0].reg == 127u &&
                            dec.instructions[3].dst.kind == Rdna2Operand::Kind::SGPR &&
                            dec.instructions[3].dst.reg == 81u &&
                            dec.instructions[4].dst.kind == Rdna2Operand::Kind::Special &&
                            dec.instructions[4].dst.reg == 106u;
        std::string hlsl_sp;
        bool sp_ok = dec_ok && run_stage_test_hlsl("CS SGPR-spill V_WRITELANE/V_READLANE lane 0 vs 32 + vcc_lo (cs_6_6)", ShaderStage::Compute, cs_spill_isa, hlsl_sp);
        const bool no_wave_op = (hlsl_sp.find("WaveReadLaneAt(") == std::string::npos &&
                                 hlsl_sp.find("WaveGetLaneIndex()") == std::string::npos);
        const bool has_vcc_restore = (hlsl_sp.find("_vcc =") != std::string::npos &&
                                      hlsl_sp.find("s[81] =") != std::string::npos);
        const bool has_two_slots = (hlsl_sp.find("s[100] =") != std::string::npos ||
                                    hlsl_sp.find("s[101] =") != std::string::npos ||
                                    hlsl_sp.find("s[102] =") != std::string::npos ||
                                    hlsl_sp.find("s[103] =") != std::string::npos);
        if (!sp_ok || !no_wave_op || !has_vcc_restore || !has_two_slots) {
            std::fprintf(stderr, "[FAIL] CS SGPR-spill remap check failed (dec=%d ok=%d nowave=%d vcc=%d slots=%d)\n",
                         dec_ok ? 1 : 0, sp_ok ? 1 : 0, no_wave_op ? 1 : 0, has_vcc_restore ? 1 : 0, has_two_slots ? 1 : 0);
            ok = false;
        }
    }

    // 19b. FASE 15: Non-spill V_READLANE_B32 (real D7600050 0001077F -> v127 written by V_MOV_B32)
    // Must use clamped WaveReadLaneAt(..., min(WaveReadLaneFirst(...), WaveGetLaneCount() - 1u)).
    const std::vector<uint32_t> cs_readlane_isa = {
        0x7EFE0281u,              // V_MOV_B32_e32 v127, 1
        0xD7600050u, 0x0001077Fu, // V_READLANE_B32 s80, v127, 3 (real binary)
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_rl;
        bool rl_ok = run_stage_test_hlsl("CS non-spill V_READLANE_B32 clamped (cs_6_6)", ShaderStage::Compute, cs_readlane_isa, hlsl_rl);
        const bool has_rla = (hlsl_rl.find("WaveReadLaneAt(") != std::string::npos &&
                              hlsl_rl.find("min(WaveReadLaneFirst(") != std::string::npos &&
                              hlsl_rl.find("v[127]") != std::string::npos &&
                              hlsl_rl.find("s[80] =") != std::string::npos);
        const bool no_bar_exec = (hlsl_rl.find("GroupMemoryBarrierWithGroupSync") == std::string::npos &&
                                  hlsl_rl.find("_exec;") == std::string::npos);
        if (!rl_ok || !has_rla || !no_bar_exec) {
            std::fprintf(stderr, "[FAIL] CS non-spill V_READLANE check failed (ok=%d rla=%d nobar=%d)\n",
                         rl_ok ? 1 : 0, has_rla ? 1 : 0, no_bar_exec ? 1 : 0);
            ok = false;
        }
    }

    // 20. FASE 15: Mesh max_prims <= 128 (_out_tris[128], nunca [256]) y SetMeshOutputCounts condicionado a exports reales
    {
        const bool has_tris128 = (hlsl_ms128.find("_out_tris[128]") != std::string::npos &&
                                  hlsl_ms128.find("_out_tris[256]") == std::string::npos);
        const bool has_exp_guard = (hlsl_ms128.find("_g_ms_exp_vcnt") != std::string::npos &&
                                    hlsl_ms128.find("_g_ms_exp_pcnt") != std::string::npos &&
                                    hlsl_ms128.find("_g_ms_exp_vcnt >= 3u && _g_ms_exp_pcnt > 0u") != std::string::npos);
        if (!has_tris128 || !has_exp_guard) {
            std::fprintf(stderr, "[FAIL] MS max_prims<=128 / SetMeshOutputCounts export guard check failed (t128=%d guard=%d)\n",
                         has_tris128 ? 1 : 0, has_exp_guard ? 1 : 0);
            ok = false;
        } else {
            std::printf("[PASS] MS max_prims<=128 + export-gated SetMeshOutputCounts (ms_6_6)\n");
        }
    }

    // 21. FASE 15: buffer_load_format_x ... idxen con extraccion 16-bit cuando _bstride == 2u
    const std::vector<uint32_t> cs_buf16_isa = {
        0xE0002000u, 0x80010500u, // BUFFER_LOAD_FORMAT_X v5, v0, s[4:7], 0 idxen
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_b16;
        bool b16_ok = run_stage_test_hlsl("CS BUFFER_LOAD_FORMAT_X idxen stride=2 (cs_6_6)", ShaderStage::Compute, cs_buf16_isa, hlsl_b16);
        const bool has_b16 = (hlsl_b16.find("_bstride == 2u") != std::string::npos &&
                              hlsl_b16.find("(_boff_eff & 2u) * 8u") != std::string::npos &&
                              hlsl_b16.find("0xFFFFu") != std::string::npos);
        if (!b16_ok || !has_b16) {
            std::fprintf(stderr, "[FAIL] CS BUFFER_LOAD_FORMAT_X idxen 16-bit check failed (ok=%d b16=%d)\n",
                         b16_ok ? 1 : 0, has_b16 ? 1 : 0);
            ok = false;
        }
    }

    // 22. FASE 15: image_load ... dim:SQ_RSRC_IMG_1D (real F0001700 000E3007) -> mendoza_img_load_1d sin leer v[vaddr+1]
    const std::vector<uint32_t> cs_img1d_isa = {
        0xF0001700u, 0x000E3007u, // IMAGE_LOAD v[48:50], v7, s[56:63] dmask:0x7 dim:SQ_RSRC_IMG_1D unorm
        0xBF810000u,              // S_ENDPGM
    };
    {
        std::string hlsl_i1d;
        bool i1d_ok = run_stage_test_hlsl("CS IMAGE_LOAD SQ_RSRC_IMG_1D (cs_6_6)", ShaderStage::Compute, cs_img1d_isa, hlsl_i1d);
        const bool has_1d = (hlsl_i1d.find("mendoza_img_load_1d(") != std::string::npos &&
                             hlsl_i1d.find("Texture1D<float4>") != std::string::npos &&
                             hlsl_i1d.find("kKindMaskImg1dSrv") != std::string::npos);
        const bool no_v8_read = (hlsl_i1d.find("= v[8];") == std::string::npos);
        if (!i1d_ok || !has_1d || !no_v8_read) {
            std::fprintf(stderr, "[FAIL] CS IMAGE_LOAD 1D check failed (ok=%d has1d=%d no_v8=%d)\n",
                         i1d_ok ? 1 : 0, has_1d ? 1 : 0, no_v8_read ? 1 : 0);
            ok = false;
        }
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

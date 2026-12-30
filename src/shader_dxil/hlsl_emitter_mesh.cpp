// ============================================================================
//  Mendoza | GTA VI — HLSL SM 6.6 Mesh Shader (ms_6_6) Emitter (M4)
//  Lowers RDNA2 NGG / Mesh Shader IR (S_SENDMSG(MSG_GS_ALLOC_REQ), EXP_POS0,
//  EXP_PARAM*, EXP_PRIM, LDS, bindless SM 6.6) into DXC-clean ms_6_6 HLSL.
// ============================================================================

#include "hlsl_emitter.h"

#include <algorithm>
#include <sstream>

namespace mendoza::shader {

bool emit_hlsl_mesh_sm66(const IrProgram& ir, uint64_t shader_hash, HlslEmitResult& out) {
    using namespace mendoza::gpu::rdna2;
    using namespace detail;

    out = HlslEmitResult{};
    if (ir.blocks.empty()) {
        return false;
    }

    const uint32_t threads_x = std::clamp(ir.ms_threads_x ? ir.ms_threads_x : 64u, 1u, 128u);
    // Keep at least p0 so fallback PS (which declares TEXCOORD0) matches cleanly.
    const uint32_t max_params = std::clamp(highest_bit_plus_one(ir.param_export_mask, 16u), 1u, 16u);
    // SM 6.6 Mesh Shader payload/output budget is strictly <= 32,768 bytes
    // (max_verts * sizeof(MSOut) + max_prims * 12 B). Keep headroom at 30,720 B.
    const uint32_t vert_bytes = (1u + max_params) * 16u;
    uint32_t max_verts = std::clamp(ir.ms_max_verts ? ir.ms_max_verts : threads_x, 3u, 128u);
    uint32_t max_prims = std::clamp(ir.ms_max_prims ? ir.ms_max_prims : threads_x, 1u, threads_x);
    constexpr uint32_t kMaxMeshOutputBytes = 30720u;
    if (max_verts * vert_bytes + max_prims * 12u > kMaxMeshOutputBytes) {
        const uint32_t prim_cap = std::min(max_prims, 128u);
        max_prims = prim_cap;
        if (max_verts * vert_bytes + max_prims * 12u > kMaxMeshOutputBytes) {
            const uint32_t avail = (kMaxMeshOutputBytes > max_prims * 12u)
                ? (kMaxMeshOutputBytes - max_prims * 12u) : (3u * vert_bytes);
            max_verts = std::clamp(avail / vert_bytes, 3u, 128u);
        }
    }

    out.target_profile = "ms_6_6";
    out.entry_point    = "main";
    out.rtv_count      = 0u;
    out.uses_depth     = false;

    std::ostringstream os;
    emit_common_preamble(os, ir, shader_hash);

    os << "groupshared uint _g_ms_vcnt;\n"
       << "groupshared uint _g_ms_pcnt;\n"
       << "groupshared uint _g_ms_exp_vcnt;\n"
       << "groupshared uint _g_ms_exp_pcnt;\n"
       << "groupshared uint _g_w64_bcast[2];\n"
       << "groupshared uint _g_w64_lane[2];\n"
       << "groupshared uint _g_w64_any[2];\n"
       << "groupshared uint _g_ms_need_sync;\n\n"
       << "struct MSOut {\n"
       << "    float4 pos : SV_Position;\n";
    for (uint32_t i = 0; i < max_params; ++i) {
        os << "    float4 p" << i << " : TEXCOORD" << i << ";\n";
    }
    os << "};\n\n"
       << "[numthreads(" << threads_x << ", 1, 1)]\n"
       << "[outputtopology(\"triangle\")]\n"
       << "void main(uint3 sv_dtid : SV_DispatchThreadID,\n"
       << "          uint3 sv_gtid : SV_GroupThreadID,\n"
       << "          uint3 sv_gid : SV_GroupID,\n"
       << "          uint sv_gidx : SV_GroupIndex,\n"
       << "          out vertices MSOut _out_verts[" << max_verts << "],\n"
       << "          out indices uint3 _out_tris[" << max_prims << "]) {\n"
       << "    if (sv_gidx == 0u) {\n"
       << "        _g_ms_vcnt = 0u;\n"
       << "        _g_ms_pcnt = 0u;\n"
       << "        _g_ms_exp_vcnt = 0u;\n"
       << "        _g_ms_exp_pcnt = 0u;\n"
       << "    }\n"
       << "    GroupMemoryBarrierWithGroupSync();\n"
       << "    MSOut _ms_vout = (MSOut)0;\n"
       << "    _ms_vout.pos = float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
       << "    uint3 _ms_prim = uint3(0u, 0u, 0u);\n"
       << "    bool _ms_wrote_v = false;\n"
       << "    bool _ms_wrote_p = false;\n";

    // Register files initialized with RDNA2 NGG/Mesh ABI entry conventions
    os << "    uint s[" << ir.num_sgprs << "];\n"
       << "    uint v[" << ir.num_vgprs << "];\n"
       << "    [unroll] for (uint _i = 0u; _i < 8u; ++_i) {\n"
       << "        uint4 _u = g_user_sgpr[_i];\n"
       << "        s[_i * 4u + 0u] = _u.x;\n"
       << "        s[_i * 4u + 1u] = _u.y;\n"
       << "        s[_i * 4u + 2u] = _u.z;\n"
       << "        s[_i * 4u + 3u] = _u.w;\n"
       << "    }\n"
       << "    for (uint _i = 32u; _i < " << ir.num_sgprs << "u; ++_i) { s[_i] = 0u; }\n"
       << "    for (uint _i = 0u; _i < " << ir.num_vgprs << "u; ++_i) { v[_i] = 0u; }\n"
       << "    uint _scc = 0u, _vcc = 0u, _exec = 1u, _m0 = 0u;\n"
       << "    v[0] = sv_gidx;\n"
       << "    v[1] = sv_gtid.x;\n"
       << "    v[2] = sv_gtid.y;\n"
       << "    v[3] = sv_dtid.x;\n";
    if (ir.num_vgprs > 5u) {
        os << "    v[5] = (sv_gid.x << 7u);\n";
    }
    if (ir.num_sgprs > 3u) {
        os << "    s[3] = (((sv_gidx >> 6u) & 0xFu) << 24u);\n";
    }

    if (ir.blocks.size() == 1u) {
        for (const auto& inst : ir.blocks[0].insts) {
            emit_ir_inst(os, inst, ir, max_params, 0u, "    ");
        }
    } else {
        // Uniform top-level lockstep loop (Candado 1: ZERO GroupMemoryBarrierWithGroupSync
        // inside divergent switch(_pc) / if(_exec) branches). Supports exact Wave64
        // WaveReadFirstLane broadcast, Wave64 s_cbranch_execz/vccz reduction, and
        // s_barrier sync across all 128 threads.
        os << "    uint _pc = 0u;\n"
           << "    uint _bcast_phase = 0u;\n"
           << "    uint _bcast_val = 0u;\n"
           << "    uint _bcast_res = 0u;\n"
           << "    uint _bcond_phase = 0u;\n"
           << "    uint _bcond_val = 0u;\n"
           << "    uint _bcond_any = 0u;\n"
           << "    bool _held_bar = false;\n"
           << "    uint _w64 = (sv_gidx >> 6u) & 1u;\n"
           << "    uint _l64 = sv_gidx & 63u;\n"
           << "    [loop] for (uint _iter = 0u; _iter < 4096u; ++_iter) {\n"
           << "        bool _done = (_pc == 0xFFFFFFFFu);\n"
           << "        bool _want_bar = false;\n"
           << "        bool _want_bcast = false;\n"
           << "        bool _want_bcond = false;\n"
           << "        if (!_done && !_held_bar) {\n"
           << "            switch (_pc) {\n";
        for (const auto& blk : ir.blocks) {
            os << "                case " << blk.id << "u: {\n";
            const bool is_w64_bcond = !blk.ends_with_endpgm &&
                (blk.branch_cond == CfgBranchCond::ExecZ ||
                 blk.branch_cond == CfgBranchCond::ExecNZ ||
                 blk.branch_cond == CfgBranchCond::VccZ ||
                 blk.branch_cond == CfgBranchCond::VccNZ);
            if (is_w64_bcond) {
                const bool is_exec = (blk.branch_cond == CfgBranchCond::ExecZ ||
                                      blk.branch_cond == CfgBranchCond::ExecNZ);
                const bool is_zero = (blk.branch_cond == CfgBranchCond::ExecZ ||
                                      blk.branch_cond == CfgBranchCond::VccZ);
                const char* creg = is_exec ? "_exec" : "_vcc";
                const std::string ft = (blk.succ_fallthrough >= 0)
                    ? (std::to_string(blk.succ_fallthrough) + "u") : "0xFFFFFFFFu";
                const std::string br = (blk.succ_branch >= 0)
                    ? (std::to_string(blk.succ_branch) + "u") : "0xFFFFFFFFu";
                os << "                    if (_bcond_phase == 0u) {\n";
                for (const auto& inst : blk.insts) {
                    emit_ir_inst(os, inst, ir, max_params, 0u, "                        ");
                }
                os << "                        _bcond_val = select(" << creg << " != 0u, 1u, 0u);\n"
                   << "                        _bcond_phase = 1u; _want_bcond = true; break;\n"
                   << "                    }\n"
                   << "                    _bcond_phase = 0u;\n"
                   << "                    _pc = select(_bcond_any " << (is_zero ? "== 0u" : "!= 0u")
                   << ", " << br << ", " << ft << "); break;\n";
            } else {
                for (const auto& inst : blk.insts) {
                    emit_ir_inst(os, inst, ir, max_params, 0u, "                    ");
                }
                emit_block_branch(os, blk, "                    ");
            }
            os << "                }\n";
        }
        os << "                default: _pc = 0xFFFFFFFFu; break;\n"
           << "            }\n"
           << "        }\n"
           << "        bool _at_bar = _held_bar || _want_bar;\n"
           << "        bool _still_alive = (_pc != 0xFFFFFFFFu);\n"
           << "        if (sv_gidx == 0u) { _g_ms_need_sync = 0u; }\n"
           << "        GroupMemoryBarrierWithGroupSync();\n"
           << "        if (_want_bcast) { InterlockedOr(_g_ms_need_sync, 2u); }\n"
           << "        if (_want_bcond) { InterlockedOr(_g_ms_need_sync, 4u); }\n"
           << "        if (_still_alive) { InterlockedOr(_g_ms_need_sync, 8u); }\n"
           << "        if (_still_alive && !_at_bar) { InterlockedOr(_g_ms_need_sync, 16u); }\n"
           << "        GroupMemoryBarrierWithGroupSync();\n"
           << "        uint _sync_flags = _g_ms_need_sync;\n"
           << "        GroupMemoryBarrierWithGroupSync();\n"
           << "        if ((_sync_flags & 2u) != 0u) {\n"
           << "            if (_l64 == 0u) { _g_w64_lane[_w64] = 64u; _g_w64_bcast[_w64] = 0u; }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "            if (_want_bcast && _exec != 0u) { InterlockedMin(_g_w64_lane[_w64], _l64); }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "            if (_want_bcast && _exec != 0u && _l64 == _g_w64_lane[_w64]) { _g_w64_bcast[_w64] = _bcast_val; }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "            if (_want_bcast) { _bcast_res = _g_w64_bcast[_w64]; }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "        }\n"
           << "        if ((_sync_flags & 4u) != 0u) {\n"
           << "            if (_l64 == 0u) { _g_w64_any[_w64] = 0u; }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "            if (_want_bcond && _bcond_val != 0u) { InterlockedOr(_g_w64_any[_w64], 1u); }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "            if (_want_bcond) { _bcond_any = _g_w64_any[_w64]; }\n"
           << "            GroupMemoryBarrierWithGroupSync();\n"
           << "        }\n"
           << "        if ((_sync_flags & 8u) == 0u) break;\n"
           << "        if ((_sync_flags & 16u) == 0u) { _held_bar = false; }\n"
           << "        else if (_at_bar) { _held_bar = true; }\n"
           << "    }\n";
    }

    // Uniform Mesh Shader output commit (strictly DXIL SM 6.6 compliant)
    os << "    if (_ms_wrote_v) { InterlockedMax(_g_ms_exp_vcnt, sv_gidx + 1u); }\n"
       << "    if (_ms_wrote_p) { InterlockedMax(_g_ms_exp_pcnt, sv_gidx + 1u); }\n"
       << "    GroupMemoryBarrierWithGroupSync();\n"
       << "    uint _final_v = 0u;\n"
       << "    uint _final_p = 0u;\n"
       << "    if (_g_ms_exp_vcnt >= 3u && _g_ms_exp_pcnt > 0u) {\n"
       << "        _final_v = min(_g_ms_exp_vcnt, " << max_verts << "u);\n"
       << "        _final_p = min(_g_ms_exp_pcnt, " << max_prims << "u);\n"
       << "        if (_g_ms_vcnt > 0u) { _final_v = min(_final_v, _g_ms_vcnt); }\n"
       << "        if (_g_ms_pcnt > 0u) { _final_p = min(_final_p, _g_ms_pcnt); }\n"
       << "        if (_final_v < 3u || _final_p == 0u) { _final_v = 0u; _final_p = 0u; }\n"
       << "    }\n"
       << "    SetMeshOutputCounts(_final_v, _final_p);\n"
       << "    if (sv_gidx < _final_v) { _out_verts[sv_gidx] = _ms_vout; }\n"
       << "    if (sv_gidx < _final_p) {\n"
       << "        uint _vmax = select(_final_v > 0u, _final_v - 1u, 0u);\n"
       << "        _out_tris[sv_gidx] = min(_ms_prim, uint3(_vmax, _vmax, _vmax));\n"
       << "    }\n"
       << "}\n";

    out.hlsl_source = os.str();
    out.ok          = true;
    return true;
}

} // namespace mendoza::shader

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
    uint32_t max_prims = std::clamp(ir.ms_max_prims ? ir.ms_max_prims : threads_x, 1u, 256u);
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
       << "groupshared uint _g_ms_pcnt;\n\n"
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
       << "    uint _scc = 0u, _vcc = 0u, _exec = 0xFFFFFFFFu, _m0 = 0u;\n"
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
        os << "    uint _pc = 0u;\n"
           << "    [loop] for (uint _iter = 0u; _iter < 1024u; ++_iter) {\n"
           << "        if (_pc == 0xFFFFFFFFu) break;\n"
           << "        switch (_pc) {\n";
        for (const auto& blk : ir.blocks) {
            os << "            case " << blk.id << "u: {\n";
            for (const auto& inst : blk.insts) {
                emit_ir_inst(os, inst, ir, max_params, 0u, "                ");
            }
            emit_block_branch(os, blk, "                ");
            os << "            }\n";
        }
        os << "            default: _pc = 0xFFFFFFFFu; break;\n"
           << "        }\n"
           << "    }\n";
    }

    // Uniform Mesh Shader output commit (strictly DXIL SM 6.6 compliant)
    os << "    if (_ms_wrote_v) { InterlockedMax(_g_ms_vcnt, sv_gidx + 1u); }\n"
       << "    if (_ms_wrote_p) { InterlockedMax(_g_ms_pcnt, sv_gidx + 1u); }\n"
       << "    GroupMemoryBarrierWithGroupSync();\n"
       << "    uint _final_v = min(_g_ms_vcnt, " << max_verts << "u);\n"
       << "    uint _final_p = min(_g_ms_pcnt, " << max_prims << "u);\n"
       << "    if (_final_v < 3u) { _final_p = 0u; }\n"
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

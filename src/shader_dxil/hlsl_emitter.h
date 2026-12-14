#pragma once
// ============================================================================
//  Mendoza | GTA VI — HLSL SM 6.6 Emitter from Typed RDNA2 IR (M3)
//  Generates DXC-clean HLSL 2021 (vs_6_6 / ps_6_6 / cs_6_6) bound to the
//  global Mendoza SM 6.6 Root Signature with hardened MendozaGuestDesc
//  validation (magic 0x4D445340u, bounds check, null slot 0 fallback, and
//  atomic invalid_guest_desc_count telemetry in UAV u0).
// ============================================================================

#include "rdna2_ir.h"

#include <sstream>
#include <string>

namespace mendoza::shader {

struct HlslEmitResult {
    std::string hlsl_source;
    std::string target_profile; // "vs_6_6", "ps_6_6", "cs_6_6", "ms_6_6"
    std::string entry_point = "main";
    uint32_t    rtv_count   = 1;
    bool        uses_depth  = false;
    bool        ok          = false;
};

/// Emits SM 6.6 HLSL source code for a lowered IrProgram (VS / PS / CS / MS).
bool emit_hlsl_sm66(const IrProgram& ir, uint64_t shader_hash, HlslEmitResult& out);

/// Emits SM 6.6 Mesh Shader (ms_6_6) HLSL source code from a lowered IrProgram.
bool emit_hlsl_mesh_sm66(const IrProgram& ir, uint64_t shader_hash, HlslEmitResult& out);

namespace detail {
uint32_t highest_bit_plus_one(uint32_t mask, uint32_t max_bits);
void emit_common_preamble(std::ostringstream& os, const IrProgram& ir, uint64_t hash);
void emit_ir_inst(std::ostringstream& os,
                  const IrInst& inst,
                  const IrProgram& ir,
                  uint32_t max_params,
                  uint32_t max_mrts,
                  const char* ind);
void emit_block_branch(std::ostringstream& os, const IrBlock& blk, const char* ind);
} // namespace detail

} // namespace mendoza::shader

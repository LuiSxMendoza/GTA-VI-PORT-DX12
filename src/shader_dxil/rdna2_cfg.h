#pragma once
// ============================================================================
//  Mendoza | GTA VI — RDNA2 Control Flow Graph & Static Analyzer (M3)
//  Builds basic blocks, predecessor/successor edges, loop/irreducible flags,
//  and Wave32/Wave64 + LDS + Export summaries from Rdna2DecodedProgram.
// ============================================================================

#include "rdna2/rdna2_types.h"

#include <cstdint>
#include <vector>

namespace mendoza::shader {

enum class CfgBranchCond : uint8_t {
    None = 0,
    Unconditional,
    Scc0,
    Scc1,
    VccZ,
    VccNZ,
    ExecZ,
    ExecNZ,
};

struct CfgBlock {
    uint32_t id               = 0;
    uint32_t start_inst       = 0;  // Inclusive index into Rdna2DecodedProgram::instructions
    uint32_t end_inst         = 0;  // Exclusive index
    uint32_t start_byte_off   = 0;
    int32_t  succ_fallthrough = -1; // Block ID or -1
    int32_t  succ_branch      = -1; // Block ID or -1
    CfgBranchCond branch_cond = CfgBranchCond::None;
    bool     ends_with_endpgm = false;
    bool     is_loop_header   = false;
    std::vector<uint32_t> preds;
};

struct Rdna2Cfg {
    std::vector<CfgBlock> blocks;
    bool     has_branches      = false;
    bool     has_back_edges    = false;
    bool     uses_wave64       = false;
    bool     uses_lds          = false;
    bool     uses_discard      = false;
    bool     is_mega_shader    = false;
    uint32_t max_sgpr_used     = 0;
    uint32_t max_vgpr_used     = 0;
    uint32_t vinterp_attr_mask = 0;
    uint32_t param_export_mask = 0;
    uint32_t mrt_export_mask   = 0;
    bool     exports_pos0      = false;
    bool     exports_prim      = false;
    bool     exports_depth     = false;
    bool     has_gs_alloc_req  = false;
};

/// Builds a deterministic CFG and static usage summary for a decoded RDNA2 stage.
bool build_rdna2_cfg(const mendoza::gpu::rdna2::Rdna2DecodedProgram& prog, Rdna2Cfg& out);

} // namespace mendoza::shader

#pragma once
// ============================================================================
//  Mendoza | GTA VI — Xbox Scarlett CreatePSO RDNA2 Descriptor Parser
// ============================================================================

#include "rdna2_types.h"

namespace mendoza::gpu::rdna2 {

/// Inspects raw Xbox Scarlett PSO qwords (`q[0..count-1]`) captured from CreatePSO/CreatePSOX
/// and extracts the verified RDNA2 shader stage payloads (VS / MS / PS / CS).
/// Graphics stages are only accepted inside the real 17-qword descriptor window (see
/// `kMaxGraphicsStageIdx` in the implementation); anything beyond it is stale memory.
bool parse_xbox_pso(const uint64_t* raw_qwords, uint32_t qword_count, XboxPsoInfo& out);

/// Detects whether a buffer starts with the 36-byte (9 DWORD) Xbox Scarlett shader prologue
/// (`D580.... 03FE.... ........` x3 before `0xBFA00003` / `SOP*`). Returns prologue byte length (`36` or `0`).
uint32_t detect_xbox_shader_prologue(const uint8_t* code, size_t size_bytes);

struct DxbcSigSemantic {
    std::string name;
    uint32_t    index     = 0;
    uint32_t    sys_val   = 0;
    uint32_t    comp_type = 0;
    uint32_t    reg       = 0;
    uint8_t     mask      = 0;
    uint8_t     rw_mask   = 0;
};

/// Parses DXBC `ISG1`/`ISGN` (when `output_sig == false`) or `OSG1`/`OSGN` (`output_sig == true`)
/// and returns all non-system-value semantics in register order.
bool extract_dxbc_non_sv_semantics(
    const uint8_t* dxbc,
    size_t dxbc_size,
    bool output_sig,
    std::vector<DxbcSigSemantic>& out);

/// Extracts a native Xbox RDNA2 shader stage from an FSSM/XBCH container embedded inside a DXBC DXIL chunk
/// (e.g. `VS_Clear_*` / `PS_Clear_*` in legacy/wrapped PSOs lacking LLVM BC bitcode).
bool extract_fssm_rdna2_from_dxbc(
    const uint8_t* dxbc,
    size_t dxbc_size,
    ShaderStage stage_hint,
    std::vector<uint8_t>& out_code,
    XboxShaderStageInfo& out_stage);

} // namespace mendoza::gpu::rdna2

#pragma once
// ============================================================================
//  Mendoza | GTA VI — AMD RDNA2 (GFX10) Minimal UI Instruction Decoder
// ============================================================================

#include "rdna2_types.h"

#include <string>

namespace mendoza::gpu::rdna2 {

/// Decodes a complete RDNA2 shader stage (skipping the Xbox 36B prologue if present,
/// decoding up to S_ENDPGM). Reports exact `unknown_opcodes` count so Hito 3.2 verification
/// confirms 100% opcode coverage (`unknown_opcodes == 0`).
bool decode_rdna2_shader(const XboxShaderStageInfo& stage_info, Rdna2DecodedProgram& out);

/// Formats a compact human-readable disassembly dump for diagnostics / Frame 420 traces.
std::string format_decoded_program(const Rdna2DecodedProgram& prog);

} // namespace mendoza::gpu::rdna2

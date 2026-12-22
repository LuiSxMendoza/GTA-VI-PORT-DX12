// ============================================================================
//  Mendoza | GTA VI — RDNA2 Control Flow Graph & Static Analyzer (M3)
// ============================================================================

#include "rdna2_cfg.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace mendoza::shader {

namespace {

using namespace mendoza::gpu::rdna2;

CfgBranchCond classify_sopp_branch(uint32_t opcode) {
    switch (opcode) {
        case 2: return CfgBranchCond::Unconditional; // S_BRANCH
        case 4: return CfgBranchCond::Scc0;          // S_CBRANCH_SCC0
        case 5: return CfgBranchCond::Scc1;          // S_CBRANCH_SCC1
        case 6: return CfgBranchCond::VccZ;          // S_CBRANCH_VCCZ
        case 7: return CfgBranchCond::VccNZ;         // S_CBRANCH_VCCNZ
        case 8: return CfgBranchCond::ExecZ;         // S_CBRANCH_EXECZ
        case 9: return CfgBranchCond::ExecNZ;        // S_CBRANCH_EXECNZ
        default: return CfgBranchCond::None;
    }
}

bool is_wave64_mnemonic(const char* m) {
    if (!m) return false;
    return std::strstr(m, "_B64") != nullptr || std::strstr(m, "_U64") != nullptr;
}

} // namespace

bool build_rdna2_cfg(const Rdna2DecodedProgram& prog, Rdna2Cfg& out) {
    out = Rdna2Cfg{};
    const size_t n = prog.instructions.size();
    if (n == 0) {
        return false;
    }

    out.max_sgpr_used     = prog.max_sgpr;
    out.max_vgpr_used     = prog.max_vgpr;
    out.param_export_mask = prog.param_export_mask;
    out.mrt_export_mask   = prog.mrt_export_mask;
    out.exports_pos0      = prog.exports_pos0;
    out.exports_prim      = prog.exports_prim;
    out.has_gs_alloc_req  = prog.has_gs_alloc_req;

    // Map instruction byte offsets to instruction indices.
    std::unordered_map<uint32_t, uint32_t> off_to_idx;
    off_to_idx.reserve(n * 2u);
    for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i) {
        off_to_idx[prog.instructions[i].offset_bytes] = i;
    }

    // Pass 1: discover block leaders and static program properties.
    std::vector<uint8_t> is_leader(n, 0u);
    is_leader[0] = 1u;

    for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i) {
        const auto& inst = prog.instructions[i];

        if (inst.encoding == Rdna2Encoding::LDS) {
            out.uses_lds = true;
        }
        if (inst.encoding == Rdna2Encoding::VINTRP) {
            if (inst.extra0 < 32u) {
                out.vinterp_attr_mask |= (1u << inst.extra0);
            }
        }
        if (inst.encoding == Rdna2Encoding::EXP && inst.opcode == 8u) {
            out.exports_depth = true;
        }
        if (inst.encoding == Rdna2Encoding::SOP1 || inst.encoding == Rdna2Encoding::SOP2) {
            if (is_wave64_mnemonic(inst.mnemonic) &&
                (inst.dst.kind == Rdna2Operand::Kind::Special ||
                 inst.src[0].kind == Rdna2Operand::Kind::Special)) {
                out.uses_wave64 = true;
            }
            // Detect PS discard pattern: S_MOV_B32/B64 EXEC, 0
            if (prog.stage == ShaderStage::Pixel &&
                inst.encoding == Rdna2Encoding::SOP1 &&
                inst.dst.kind == Rdna2Operand::Kind::Special &&
                (inst.dst.reg == 126u || inst.dst.reg == 127u) &&
                inst.src[0].kind == Rdna2Operand::Kind::InlineInt &&
                inst.src[0].literal == 0u) {
                out.uses_discard = true;
            }
        }

        if (inst.encoding == Rdna2Encoding::SOPP) {
            if (inst.opcode == 1u) { // S_ENDPGM
                if (i + 1u < n) {
                    is_leader[i + 1u] = 1u;
                }
            } else if (prog.stage == ShaderStage::Mesh && inst.opcode == 10u) {
                // Split right after S_BARRIER in Mesh shaders so the uniform lockstep
                // barrier at the top of the dispatch loop resumes at the next instruction.
                if (i + 1u < n) {
                    is_leader[i + 1u] = 1u;
                }
            } else {
                const CfgBranchCond cond = classify_sopp_branch(inst.opcode);
                if (cond != CfgBranchCond::None) {
                    out.has_branches = true;
                    const int16_t simm16 = static_cast<int16_t>(inst.extra0 & 0xFFFFu);
                    const int64_t next_off =
                        static_cast<int64_t>(inst.offset_bytes) +
                        static_cast<int64_t>(inst.dword_count) * 4ll;
                    const int64_t target_off = next_off + static_cast<int64_t>(simm16) * 4ll;
                    if (target_off >= 0) {
                        auto it = off_to_idx.find(static_cast<uint32_t>(target_off));
                        if (it != off_to_idx.end()) {
                            is_leader[it->second] = 1u;
                        }
                    }
                    if (i + 1u < n) {
                        is_leader[i + 1u] = 1u;
                    }
                }
            }
        }
        // Split around V_READFIRSTLANE_B32 in Mesh shaders so Wave64 broadcast
        // can run via the uniform top-level lockstep loop without divergent GroupSync.
        if (prog.stage == ShaderStage::Mesh &&
            inst.mnemonic && std::strcmp(inst.mnemonic, "V_READFIRSTLANE_B32") == 0) {
            is_leader[i] = 1u;
            if (i + 1u < n) {
                is_leader[i + 1u] = 1u;
            }
        }
    }

    // Pass 2: build basic blocks.
    std::vector<int32_t> inst_to_block(n, -1);
    for (uint32_t i = 0; i < static_cast<uint32_t>(n); ++i) {
        if (!is_leader[i]) continue;
        CfgBlock blk{};
        blk.id             = static_cast<uint32_t>(out.blocks.size());
        blk.start_inst     = i;
        blk.start_byte_off = prog.instructions[i].offset_bytes;
        uint32_t j = i + 1u;
        while (j < static_cast<uint32_t>(n) && !is_leader[j]) {
            ++j;
        }
        blk.end_inst = j;
        for (uint32_t k = i; k < j; ++k) {
            inst_to_block[k] = static_cast<int32_t>(blk.id);
        }
        out.blocks.push_back(std::move(blk));
    }

    // Pass 3: wire successor and predecessor edges.
    for (auto& blk : out.blocks) {
        if (blk.end_inst <= blk.start_inst) continue;
        const auto& last = prog.instructions[blk.end_inst - 1u];

        if (last.encoding == Rdna2Encoding::SOPP && last.opcode == 1u) {
            blk.ends_with_endpgm = true;
            continue;
        }

        if (last.encoding == Rdna2Encoding::SOPP) {
            const CfgBranchCond cond = classify_sopp_branch(last.opcode);
            if (cond != CfgBranchCond::None) {
                blk.branch_cond = cond;
                const int16_t simm16 = static_cast<int16_t>(last.extra0 & 0xFFFFu);
                const int64_t next_off =
                    static_cast<int64_t>(last.offset_bytes) +
                    static_cast<int64_t>(last.dword_count) * 4ll;
                const int64_t target_off = next_off + static_cast<int64_t>(simm16) * 4ll;
                if (target_off >= 0) {
                    auto it = off_to_idx.find(static_cast<uint32_t>(target_off));
                    if (it != off_to_idx.end()) {
                        const int32_t target_blk = inst_to_block[it->second];
                        blk.succ_branch = target_blk;
                        if (target_blk >= 0 && static_cast<uint32_t>(target_blk) <= blk.id) {
                            out.has_back_edges = true;
                            out.blocks[static_cast<size_t>(target_blk)].is_loop_header = true;
                        }
                    }
                }
                if (cond != CfgBranchCond::Unconditional && blk.end_inst < n) {
                    blk.succ_fallthrough = inst_to_block[blk.end_inst];
                }
                continue;
            }
        }

        if (blk.end_inst < n) {
            blk.succ_fallthrough = inst_to_block[blk.end_inst];
        } else {
            blk.ends_with_endpgm = true;
        }
    }

    for (const auto& blk : out.blocks) {
        auto add_pred = [&](int32_t succ) {
            if (succ < 0 || static_cast<size_t>(succ) >= out.blocks.size()) return;
            auto& preds = out.blocks[static_cast<size_t>(succ)].preds;
            if (std::find(preds.begin(), preds.end(), blk.id) == preds.end()) {
                preds.push_back(blk.id);
            }
        };
        add_pred(blk.succ_fallthrough);
        add_pred(blk.succ_branch);
    }

    // Classify mega-shader threshold for runtime concurrency semaphore (max 1 concurrent).
    out.is_mega_shader = (prog.instructions.size() >= 600u) || (out.blocks.size() >= 40u);
    return !out.blocks.empty();
}

} // namespace mendoza::shader

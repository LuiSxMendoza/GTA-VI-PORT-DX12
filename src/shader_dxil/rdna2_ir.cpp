// ============================================================================
//  Mendoza | GTA VI — Typed SSA IR Lowering for RDNA2 → HLSL SM 6.6 (M3)
// ============================================================================

#include "rdna2_ir.h"

#include <algorithm>
#include <cstring>

namespace mendoza::shader {

namespace {

using namespace mendoza::gpu::rdna2;

bool mnem_eq(const char* a, const char* b) {
    return a && b && std::strcmp(a, b) == 0;
}

bool mnem_starts(const char* a, const char* prefix) {
    if (!a || !prefix) return false;
    return std::strncmp(a, prefix, std::strlen(prefix)) == 0;
}

bool mnem_contains(const char* a, const char* sub) {
    return a && sub && std::strstr(a, sub) != nullptr;
}

class IrBuilder {
public:
    explicit IrBuilder(IrProgram& prog,
                       const std::unordered_map<uint32_t, uint32_t>* spill_sgpr_map = nullptr,
                       std::unordered_map<std::string, uint64_t>* audit_fallbacks = nullptr)
        : prog_(prog), spill_sgpr_map_(spill_sgpr_map), audit_fallbacks_(audit_fallbacks) {}

    void record_audit_fallback(const char* kind, const char* mnem) {
        if (!audit_fallbacks_) return;
        std::string key = kind ? kind : "FALLBACK";
        key.push_back(':');
        key += (mnem && mnem[0] != '\0') ? mnem : "<null>";
        ++(*audit_fallbacks_)[key];
    }

    void begin_block(const CfgBlock& cb) {
        IrBlock blk{};
        blk.id               = cb.id;
        blk.succ_fallthrough = cb.succ_fallthrough;
        blk.succ_branch      = cb.succ_branch;
        blk.branch_cond      = cb.branch_cond;
        blk.ends_with_endpgm = cb.ends_with_endpgm;
        prog_.blocks.push_back(std::move(blk));
        cur_ = &prog_.blocks.back();
    }

    IrValueId emit(IrOp op, IrType type,
                   IrValueId s0 = kInvalidIrValue,
                   IrValueId s1 = kInvalidIrValue,
                   IrValueId s2 = kInvalidIrValue,
                   IrValueId s3 = kInvalidIrValue,
                   uint32_t imm0 = 0, uint32_t imm1 = 0,
                   uint32_t imm2 = 0, uint32_t imm3 = 0) {
        IrInst inst{};
        inst.id   = (type == IrType::Void) ? kInvalidIrValue : next_id_++;
        inst.op   = op;
        inst.type = type;
        inst.src[0] = s0;
        inst.src[1] = s1;
        inst.src[2] = s2;
        inst.src[3] = s3;
        if (s3 != kInvalidIrValue) inst.src_count = 4;
        else if (s2 != kInvalidIrValue) inst.src_count = 3;
        else if (s1 != kInvalidIrValue) inst.src_count = 2;
        else if (s0 != kInvalidIrValue) inst.src_count = 1;
        inst.imm0 = imm0;
        inst.imm1 = imm1;
        inst.imm2 = imm2;
        inst.imm3 = imm3;
        cur_->insts.push_back(inst);
        return inst.id;
    }

    IrValueId const_u32(uint32_t v) {
        return emit(IrOp::ConstU32, IrType::U32,
                    kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, v);
    }

    IrValueId const_f32_bits(uint32_t bits) {
        return emit(IrOp::ConstF32, IrType::F32,
                    kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, bits);
    }

    IrValueId read_reg(IrRegFile file, uint32_t idx) {
        if (file == IrRegFile::SGPR) {
            idx = std::min(idx, prog_.num_sgprs - 1u);
        } else if (file == IrRegFile::VGPR) {
            idx = std::min(idx, prog_.num_vgprs - 1u);
        }
        return emit(IrOp::ReadReg, IrType::U32,
                    kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue,
                    static_cast<uint32_t>(file), idx);
    }

    void write_reg(IrRegFile file, uint32_t idx, IrValueId val) {
        if (val == kInvalidIrValue) return;
        if (file == IrRegFile::SGPR) {
            idx = std::min(idx, prog_.num_sgprs - 1u);
        } else if (file == IrRegFile::VGPR) {
            idx = std::min(idx, prog_.num_vgprs - 1u);
        }
        emit(IrOp::WriteReg, IrType::Void, val,
             kInvalidIrValue, kInvalidIrValue, kInvalidIrValue,
             static_cast<uint32_t>(file), idx);
    }

    IrValueId read_operand_u32(const Rdna2Operand& op) {
        switch (op.kind) {
            case Rdna2Operand::Kind::SGPR:
                return read_reg(IrRegFile::SGPR, op.reg);
            case Rdna2Operand::Kind::VGPR:
                return read_reg(IrRegFile::VGPR, op.reg);
            case Rdna2Operand::Kind::InlineInt:
            case Rdna2Operand::Kind::InlineFloat:
            case Rdna2Operand::Kind::Literal32:
                return const_u32(op.literal);
            case Rdna2Operand::Kind::Special:
                if (op.reg == 106u || op.reg == 107u) return read_reg(IrRegFile::VCC, 0);
                if (op.reg == 124u) return read_reg(IrRegFile::M0, 0);
                if (op.reg == 126u || op.reg == 127u) return read_reg(IrRegFile::EXEC, 0);
                if (op.reg == 253u) return read_reg(IrRegFile::SCC, 0);
                return const_u32(0u);
            default:
                return const_u32(0u);
        }
    }

    IrValueId read_operand_f32(const Rdna2Operand& op, bool abs_mod = false, bool neg_mod = false) {
        IrValueId v = kInvalidIrValue;
        if (op.kind == Rdna2Operand::Kind::InlineFloat || op.kind == Rdna2Operand::Kind::Literal32) {
            v = const_f32_bits(op.literal);
        } else {
            IrValueId u = read_operand_u32(op);
            v = emit(IrOp::BitCastF32, IrType::F32, u);
        }
        if (abs_mod || op.abs) v = emit(IrOp::FAbs, IrType::F32, v);
        if (neg_mod || op.neg) v = emit(IrOp::FNeg, IrType::F32, v);
        return v;
    }

    void write_operand_u32(const Rdna2Operand& dst, IrValueId val) {
        if (val == kInvalidIrValue) return;
        switch (dst.kind) {
            case Rdna2Operand::Kind::SGPR:
                write_reg(IrRegFile::SGPR, dst.reg, val);
                break;
            case Rdna2Operand::Kind::VGPR:
                write_reg(IrRegFile::VGPR, dst.reg, val);
                break;
            case Rdna2Operand::Kind::Special:
                if (dst.reg == 106u || dst.reg == 107u) write_reg(IrRegFile::VCC, 0, val);
                else if (dst.reg == 124u) write_reg(IrRegFile::M0, 0, val);
                else if (dst.reg == 126u || dst.reg == 127u) write_reg(IrRegFile::EXEC, 0, val);
                else if (dst.reg == 253u) write_reg(IrRegFile::SCC, 0, val);
                break;
            default:
                break;
        }
    }

    void write_operand_f32(const Rdna2Operand& dst, IrValueId fval, bool clamp_mod = false, uint32_t omod = 0u) {
        if (fval == kInvalidIrValue) return;
        if (omod == 1u) {
            fval = emit(IrOp::FMul, IrType::F32, fval, const_f32_bits(0x40000000u)); // * 2.0f
        } else if (omod == 2u) {
            fval = emit(IrOp::FMul, IrType::F32, fval, const_f32_bits(0x40800000u)); // * 4.0f
        } else if (omod == 3u) {
            fval = emit(IrOp::FMul, IrType::F32, fval, const_f32_bits(0x3F000000u)); // * 0.5f
        }
        if (clamp_mod) {
            fval = emit(IrOp::FSat, IrType::F32, fval);
        }
        IrValueId u = emit(IrOp::BitCastU32, IrType::U32, fval);
        write_operand_u32(dst, u);
    }

    void write_vop3_sdst(uint32_t sdst, IrValueId val) {
        if (val == kInvalidIrValue) return;
        if (sdst == 106u || sdst == 107u) write_reg(IrRegFile::VCC, 0, val);
        else if (sdst == 126u || sdst == 127u) write_reg(IrRegFile::EXEC, 0, val);
        else if (sdst < 106u) write_reg(IrRegFile::SGPR, sdst, val);
    }

    // SDWA (Sub-Dword Addressing): selects a sub-dword lane (BYTE_0/1, WORD_0/1, DWORD)
    // from a 32-bit register, applying SEXT/NEG/ABS per the VOP1/VOP2/VOPC_SDWA layout.
    IrValueId read_sdwa_u32(const Rdna2Operand& op, uint32_t sel, bool sext) {
        IrValueId full = read_operand_u32(op);
        IrValueId r = full;
        switch (sel & 7u) {
            case 0u: // BYTE_0
                r = emit(IrOp::AndU32, IrType::U32, full, const_u32(0xFFu));
                break;
            case 1u: // BYTE_1
                r = emit(IrOp::AndU32, IrType::U32,
                         emit(IrOp::LshrU32, IrType::U32, full, const_u32(8u)), const_u32(0xFFu));
                break;
            case 2u: // BYTE_2
                r = emit(IrOp::AndU32, IrType::U32,
                         emit(IrOp::LshrU32, IrType::U32, full, const_u32(16u)), const_u32(0xFFu));
                break;
            case 3u: // BYTE_3
                r = emit(IrOp::LshrU32, IrType::U32, full, const_u32(24u));
                break;
            case 4u: // WORD_0
                r = emit(IrOp::AndU32, IrType::U32, full, const_u32(0xFFFFu));
                break;
            case 5u: // WORD_1
                r = emit(IrOp::LshrU32, IrType::U32, full, const_u32(16u));
                break;
            default: // DWORD (6/7) or reserved
                r = full;
                break;
        }
        if (sext) {
            if ((sel & 7u) <= 1u) {
                r = emit(IrOp::BfeI32, IrType::U32, full, const_u32(0u), const_u32(8u));
                if ((sel & 7u) == 1u) {
                    r = emit(IrOp::BfeI32, IrType::U32, full, const_u32(8u), const_u32(8u));
                }
            } else if ((sel & 7u) == 2u) {
                r = emit(IrOp::BfeI32, IrType::U32, full, const_u32(16u), const_u32(8u));
            } else if ((sel & 7u) == 3u) {
                r = emit(IrOp::AshrI32, IrType::U32, full, const_u32(24u));
            } else if ((sel & 7u) == 4u) {
                r = emit(IrOp::BfeI32, IrType::U32, full, const_u32(0u), const_u32(16u));
            } else if ((sel & 7u) == 5u) {
                r = emit(IrOp::BfeI32, IrType::U32, full, const_u32(16u), const_u32(16u));
            }
        }
        return r;
    }

    IrValueId read_sdwa_src_u32(const Rdna2Instruction& inst, uint32_t idx) {
        const uint32_t w1 = inst.extra1;
        if (idx == 0u) {
            const uint32_t sel = (w1 >> 16) & 7u; // SRC0_SEL
            const bool sext = ((w1 >> 19) & 1u) != 0u; // SRC0_SEXT
            return read_sdwa_u32(inst.src[0], sel, sext);
        }
        const uint32_t sel = (w1 >> 24) & 7u; // SRC1_SEL
        const bool sext = ((w1 >> 27) & 1u) != 0u; // SRC1_SEXT
        return read_sdwa_u32(inst.src[1], sel, sext);
    }

    IrValueId read_sdwa_src_f32(const Rdna2Instruction& inst, uint32_t idx) {
        const uint32_t w1 = inst.extra1;
        const uint32_t sel = (idx == 0u) ? ((w1 >> 16) & 7u) : ((w1 >> 24) & 7u);
        const bool sext = (idx == 0u) ? (((w1 >> 19) & 1u) != 0u) : (((w1 >> 27) & 1u) != 0u);
        const bool neg = (idx == 0u) ? (((w1 >> 20) & 1u) != 0u) : (((w1 >> 28) & 1u) != 0u);
        const bool abs = (idx == 0u) ? (((w1 >> 21) & 1u) != 0u) : (((w1 >> 29) & 1u) != 0u);
        IrValueId u = read_sdwa_u32(inst.src[idx], sel, sext);
        IrValueId f = emit(IrOp::BitCastF32, IrType::F32, u);
        if (abs) f = emit(IrOp::FAbs, IrType::F32, f);
        if (neg) f = emit(IrOp::FNeg, IrType::F32, f);
        return f;
    }

    void write_sdwa_u32(const Rdna2Instruction& inst, IrValueId val, bool is_f32 = false, bool clamp = false) {
        if (val == kInvalidIrValue) return;
        if (inst.dst.kind != Rdna2Operand::Kind::VGPR) {
            write_operand_u32(inst.dst, val);
            return;
        }
        const uint32_t w1 = inst.extra1;
        const uint32_t dst_sel = (w1 >> 8) & 7u;    // DST_SEL
        const uint32_t dst_unused = (w1 >> 11) & 3u; // DST_UNUSED
        const uint32_t omod = (w1 >> 14) & 3u;      // OMOD
        const bool cl = clamp || (((w1 >> 13) & 1u) != 0u); // CLAMP
        IrValueId cur = read_operand_u32(inst.dst);

        if (is_f32) {
            if (cl) val = emit(IrOp::FSat, IrType::F32, val);
            // OMOD: 0=none, 1=*2, 2=*4, 3=*0.5 (apply on float value via bitcast)
            if (omod != 0u) {
                IrValueId u = emit(IrOp::BitCastU32, IrType::U32, val);
                IrValueId f = emit(IrOp::BitCastF32, IrType::F32, u);
                if (omod == 1u) f = emit(IrOp::FMul, IrType::F32, f, const_f32_bits(0x40000000u));
                else if (omod == 2u) f = emit(IrOp::FMul, IrType::F32, f, const_f32_bits(0x40800000u));
                else f = emit(IrOp::FMul, IrType::F32, f, const_f32_bits(0x3F000000u));
                val = emit(IrOp::BitCastU32, IrType::U32, f);
            } else {
                val = emit(IrOp::BitCastU32, IrType::U32, val);
            }
        } else {
            // Integer path: OMOD/CLAMP do not apply.
        }

        IrValueId result = kInvalidIrValue;
        if (dst_sel == 6u || dst_sel == 7u) { // DWORD
            result = val;
        } else {
            // Build the merged 32-bit destination preserving unused lanes per DST_UNUSED.
            IrValueId keep_mask = const_u32(0u);
            IrValueId ins_bits = const_u32(0u);
            uint32_t keep = 0u, shift = 0u, width = 0u;
            if (dst_sel == 0u || dst_sel == 1u || dst_sel == 2u || dst_sel == 3u) {
                shift = dst_sel * 8u; width = 8u;
            } else { // WORD_0 (4) or WORD_1 (5)
                shift = (dst_sel == 5u) ? 16u : 0u; width = 16u;
            }
            const uint32_t lane_mask = (width == 32u) ? 0xFFFFFFFFu : ((1u << width) - 1u);
            const uint32_t field_mask = lane_mask << shift;
            if (dst_unused == 0u) {
                // UNUSED_PRESERVE: keep the bits outside the destination lane.
                keep = ~field_mask;
            } else if (dst_unused == 1u) {
                // UNUSED_SEXT: sign-extend the destination lane into unused high bits.
                keep = ~field_mask;
            } else {
                // UNUSED_ZERO (2) or reserved: zero unused bits.
                keep = 0u;
            }
            IrValueId masked_val = emit(IrOp::AndU32, IrType::U32, val, const_u32(lane_mask));
            IrValueId shifted_val = (shift == 0u) ? masked_val
                : emit(IrOp::ShlU32, IrType::U32, masked_val, const_u32(shift));
            if (keep != 0u) {
                IrValueId kept = emit(IrOp::AndU32, IrType::U32, cur, const_u32(keep));
                result = emit(IrOp::OrU32, IrType::U32, kept, shifted_val);
            } else {
                result = shifted_val;
            }
            if (dst_unused == 1u && shift + width < 32u) {
                // Sign-extend from the destination lane MSB into bits above it.
                IrValueId sign_bit = emit(IrOp::LshrU32, IrType::U32, shifted_val,
                                          const_u32(shift + width - 1u));
                IrValueId neg_mask = emit(IrOp::SubU32, IrType::U32, const_u32(0u), sign_bit);
                IrValueId high_bits = const_u32(0xFFFFFFFFu << (shift + width));
                IrValueId ext = emit(IrOp::AndU32, IrType::U32, neg_mask, high_bits);
                result = emit(IrOp::OrU32, IrType::U32, result, ext);
            }
        }
        write_operand_u32(inst.dst, result);
    }

    void lower_instruction(const Rdna2Instruction& inst) {
        const char* m = inst.mnemonic;
        switch (inst.encoding) {
            case Rdna2Encoding::SOPP:
                lower_sopp(inst);
                return;
            case Rdna2Encoding::SOP1:
                lower_sop1(inst, m);
                return;
            case Rdna2Encoding::SOP2:
                lower_sop2(inst, m);
                return;
            case Rdna2Encoding::SOPC:
                lower_sopc(inst, m);
                return;
            case Rdna2Encoding::SOPK:
                lower_sopk(inst, m);
                return;
            case Rdna2Encoding::VOP1:
                lower_vop1(inst, m);
                return;
            case Rdna2Encoding::VOP2:
                lower_vop2(inst, m);
                return;
            case Rdna2Encoding::VOP3:
                lower_vop3(inst, m);
                return;
            case Rdna2Encoding::VOP3P:
                lower_vop3p(inst, m);
                return;
            case Rdna2Encoding::VOPC:
                lower_vopc(inst, m);
                return;
            case Rdna2Encoding::VINTRP:
                lower_vintrp(inst);
                return;
            case Rdna2Encoding::SMEM:
                lower_smem(inst, m);
                return;
            case Rdna2Encoding::MUBUF:
            case Rdna2Encoding::MTBUF:
                lower_mubuf(inst, m);
                return;
            case Rdna2Encoding::MIMG:
                lower_mimg(inst, m);
                return;
            case Rdna2Encoding::LDS:
                lower_lds(inst, m);
                return;
            case Rdna2Encoding::FLAT:
                lower_flat(inst, m);
                return;
            case Rdna2Encoding::EXP:
                lower_exp(inst);
                return;
            default:
                record_audit_fallback("UNKNOWN_ENC", m);
                ++prog_.unknown_inst_count;
                return;
        }
    }

private:
    void lower_sopp(const Rdna2Instruction& inst) {
        if (inst.opcode == 1u) {
            emit(IrOp::EndPgm, IrType::Void);
        } else if (inst.opcode == 10u) { // S_BARRIER
            emit(IrOp::GroupBarrier, IrType::Void);
        } else if (inst.opcode == 16u && (inst.extra0 & 0xFu) == 9u) { // S_SENDMSG(MSG_GS_ALLOC_REQ)
            IrValueId m0 = read_reg(IrRegFile::M0, 0);
            emit(IrOp::MeshAllocReq, IrType::Void, m0);
        }
        // Waitcnt, nop, branches (handled by CFG) require no extra IR op.
        ++prog_.lifted_inst_count;
    }

    void lower_sop1(const Rdna2Instruction& inst, const char* m) {
        // Detect PS discard: S_MOV_B32/B64 EXEC, 0
        if (prog_.stage == ShaderStage::Pixel &&
            inst.dst.kind == Rdna2Operand::Kind::Special &&
            (inst.dst.reg == 126u || inst.dst.reg == 127u) &&
            inst.src[0].kind == Rdna2Operand::Kind::InlineInt &&
            inst.src[0].literal == 0u) {
            emit(IrOp::Discard, IrType::Void);
            ++prog_.lifted_inst_count;
            return;
        }

        // Mesh/Compute EXEC mask updates (e.g. s_mov_b64 exec, 1 / -1 / 0)
        if (inst.dst.kind == Rdna2Operand::Kind::Special &&
            (inst.dst.reg == 126u || inst.dst.reg == 127u) &&
            mnem_starts(m, "S_MOV")) {
            if (inst.src[0].kind == Rdna2Operand::Kind::InlineInt ||
                inst.src[0].kind == Rdna2Operand::Kind::Literal32) {
                const uint32_t lit = inst.src[0].literal;
                if (lit == 0u) {
                    write_reg(IrRegFile::EXEC, 0, const_u32(0u));
                } else if (lit == 0xFFFFFFFFu) {
                    write_reg(IrRegFile::EXEC, 0,
                              const_u32((prog_.stage == ShaderStage::Mesh || prog_.stage == ShaderStage::Compute)
                                        ? 1u : 0xFFFFFFFFu));
                } else if (prog_.stage == ShaderStage::Mesh || prog_.stage == ShaderStage::Compute) {
                    IrValueId active = emit(IrOp::ExecFromMask64, IrType::U32, const_u32(lit));
                    write_reg(IrRegFile::EXEC, 0, active);
                } else {
                    write_reg(IrRegFile::EXEC, 0, const_u32(lit));
                }
                ++prog_.lifted_inst_count;
                return;
            }
            if (prog_.stage == ShaderStage::Mesh || prog_.stage == ShaderStage::Compute) {
                IrValueId sv = read_operand_u32(inst.src[0]);
                IrValueId active = emit(IrOp::SelectU32, IrType::U32,
                                        emit(IrOp::CmpNeU32, IrType::Bool, sv, const_u32(0u)),
                                        const_u32(1u), const_u32(0u));
                write_reg(IrRegFile::EXEC, 0, active);
                ++prog_.lifted_inst_count;
                return;
            }
        }

        if (mnem_eq(m, "S_MOV_B64") && inst.dst.kind == Rdna2Operand::Kind::SGPR) {
            IrValueId lo = read_operand_u32(inst.src[0]);
            IrValueId hi = kInvalidIrValue;
            if (inst.src[0].kind == Rdna2Operand::Kind::SGPR) {
                hi = read_reg(IrRegFile::SGPR, inst.src[0].reg + 1u);
            } else if (inst.src[0].kind == Rdna2Operand::Kind::InlineInt ||
                       inst.src[0].kind == Rdna2Operand::Kind::Literal32) {
                hi = const_u32((inst.src[0].literal & 0x80000000u) ? 0xFFFFFFFFu : 0u);
            } else {
                hi = const_u32(0u);
            }
            write_reg(IrRegFile::SGPR, inst.dst.reg, lo);
            write_reg(IrRegFile::SGPR, inst.dst.reg + 1u, hi);
            ++prog_.lifted_inst_count;
            return;
        }

        IrValueId s0 = read_operand_u32(inst.src[0]);
        auto emit_exec_norm = [&](IrValueId v) -> IrValueId {
            IrValueId nz = emit(IrOp::CmpNeU32, IrType::Bool, v, const_u32(0u));
            return emit(IrOp::SelectU32, IrType::U32, nz, const_u32(1u), const_u32(0u));
        };
        if (mnem_starts(m, "S_AND_SAVEEXEC") || mnem_starts(m, "S_OR_SAVEEXEC") ||
            mnem_starts(m, "S_XOR_SAVEEXEC") || mnem_starts(m, "S_ANDN2_SAVEEXEC") ||
            mnem_starts(m, "S_ANDN2_WREXEC")) {
            IrValueId old_exec = read_reg(IrRegFile::EXEC, 0);
            IrValueId old_b = emit_exec_norm(old_exec);
            IrValueId s0_b  = emit_exec_norm(s0);
            IrValueId new_exec = old_b;
            if (mnem_starts(m, "S_AND_SAVEEXEC")) {
                new_exec = emit(IrOp::AndU32, IrType::U32, old_b, s0_b);
            } else if (mnem_starts(m, "S_OR_SAVEEXEC")) {
                new_exec = emit(IrOp::OrU32, IrType::U32, old_b, s0_b);
            } else if (mnem_starts(m, "S_XOR_SAVEEXEC")) {
                new_exec = emit(IrOp::XorU32, IrType::U32, old_b, s0_b);
            } else if (mnem_starts(m, "S_ANDN2_SAVEEXEC")) {
                IrValueId nold = emit(IrOp::XorU32, IrType::U32, old_b, const_u32(1u));
                new_exec = emit(IrOp::AndU32, IrType::U32, s0_b, nold);
            } else { // S_ANDN2_WREXEC
                IrValueId ns0 = emit(IrOp::XorU32, IrType::U32, s0_b, const_u32(1u));
                new_exec = emit(IrOp::AndU32, IrType::U32, old_b, ns0);
            }
            if (mnem_starts(m, "S_ANDN2_WREXEC")) {
                write_operand_u32(inst.dst, new_exec);
            } else {
                write_operand_u32(inst.dst, old_exec);
            }
            write_reg(IrRegFile::EXEC, 0, new_exec);
            write_reg(IrRegFile::SCC, 0, new_exec);
            ++prog_.lifted_inst_count;
            return;
        }
        IrValueId res = s0;
        if (mnem_starts(m, "S_MOV") || mnem_starts(m, "S_WQM")) {
            res = s0;
        } else if (mnem_starts(m, "S_BITSET1")) {
            IrValueId bit = emit(IrOp::ShlU32, IrType::U32, const_u32(1u), s0);
            res = emit(IrOp::OrU32, IrType::U32, read_operand_u32(inst.dst), bit);
        } else if (mnem_starts(m, "S_BITSET0")) {
            IrValueId bit = emit(IrOp::ShlU32, IrType::U32, const_u32(1u), s0);
            IrValueId nbit = emit(IrOp::NotU32, IrType::U32, bit);
            res = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.dst), nbit);
        } else if (mnem_eq(m, "S_SEXT_I32_I16")) {
            res = emit(IrOp::BfeI32, IrType::U32, s0, const_u32(0u), const_u32(16u));
        } else if (mnem_eq(m, "S_SEXT_I32_I8")) {
            res = emit(IrOp::BfeI32, IrType::U32, s0, const_u32(0u), const_u32(8u));
        } else if (mnem_eq(m, "S_NOT_B64")) {
            IrValueId nz = emit(IrOp::CmpNeU32, IrType::Bool, s0, const_u32(0u));
            res = emit(IrOp::SelectU32, IrType::U32, nz, const_u32(0u), const_u32(1u));
        } else if (mnem_starts(m, "S_NOT")) {
            res = emit(IrOp::NotU32, IrType::U32, s0);
        } else if (mnem_starts(m, "S_BREV")) {
            res = emit(IrOp::BitRevU32, IrType::U32, s0);
        } else if (mnem_starts(m, "S_BCNT1")) {
            res = emit(IrOp::CountBitsU32, IrType::U32, s0);
        } else if (mnem_starts(m, "S_FF1")) {
            res = emit(IrOp::FirstBitLoU32, IrType::U32, s0);
        } else if (mnem_starts(m, "S_FLBIT")) {
            res = emit(IrOp::FirstBitHiU32, IrType::U32, s0);
        } else if (mnem_starts(m, "S_ABS")) {
            IrValueId neg = emit(IrOp::SubU32, IrType::U32, const_u32(0u), s0);
            res = emit(IrOp::MaxI32, IrType::U32, s0, neg);
        } else {
            record_audit_fallback("SOP1_FB", m);
        }
        write_operand_u32(inst.dst, res);
        ++prog_.lifted_inst_count;
    }

    void lower_sop2(const Rdna2Instruction& inst, const char* m) {
        IrValueId a = read_operand_u32(inst.src[0]);
        IrValueId b = read_operand_u32(inst.src[1]);
        IrValueId r = a;
        bool sets_scc = true;

        if (mnem_eq(m, "S_ADD_U32")) {
            r = emit(IrOp::AddU32, IrType::U32, a, b);
            IrValueId ov = emit(IrOp::CmpLtU32, IrType::Bool, r, a);
            write_reg(IrRegFile::SCC, 0, emit(IrOp::SelectU32, IrType::U32, ov, const_u32(1u), const_u32(0u)));
            sets_scc = false;
        } else if (mnem_eq(m, "S_SUB_U32")) {
            r = emit(IrOp::SubU32, IrType::U32, a, b);
            IrValueId bo = emit(IrOp::CmpLtU32, IrType::Bool, a, b);
            write_reg(IrRegFile::SCC, 0, emit(IrOp::SelectU32, IrType::U32, bo, const_u32(1u), const_u32(0u)));
            sets_scc = false;
        } else if (mnem_eq(m, "S_ADDC_U32")) {
            IrValueId cin = emit(IrOp::AndU32, IrType::U32, read_reg(IrRegFile::SCC, 0), const_u32(1u));
            IrValueId t = emit(IrOp::AddU32, IrType::U32, a, b);
            r = emit(IrOp::AddU32, IrType::U32, t, cin);
            IrValueId c0 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, t, a), const_u32(1u), const_u32(0u));
            IrValueId c1 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, r, t), const_u32(1u), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, emit(IrOp::OrU32, IrType::U32, c0, c1));
            sets_scc = false;
        } else if (mnem_eq(m, "S_SUBB_U32")) {
            IrValueId bin = emit(IrOp::AndU32, IrType::U32, read_reg(IrRegFile::SCC, 0), const_u32(1u));
            IrValueId t = emit(IrOp::SubU32, IrType::U32, a, b);
            r = emit(IrOp::SubU32, IrType::U32, t, bin);
            IrValueId b0 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, a, b), const_u32(1u), const_u32(0u));
            IrValueId b1 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, t, bin), const_u32(1u), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, emit(IrOp::OrU32, IrType::U32, b0, b1));
            sets_scc = false;
        } else if (mnem_eq(m, "S_ADD_I32")) {
            r = emit(IrOp::AddU32, IrType::U32, a, b);
            IrValueId same = emit(IrOp::NotU32, IrType::U32, emit(IrOp::XorU32, IrType::U32, a, b));
            IrValueId diff = emit(IrOp::XorU32, IrType::U32, a, r);
            IrValueId ov = emit(IrOp::AndU32, IrType::U32,
                                emit(IrOp::LshrU32, IrType::U32, emit(IrOp::AndU32, IrType::U32, same, diff), const_u32(31u)),
                                const_u32(1u));
            write_reg(IrRegFile::SCC, 0, ov);
            sets_scc = false;
        } else if (mnem_eq(m, "S_SUB_I32")) {
            r = emit(IrOp::SubU32, IrType::U32, a, b);
            IrValueId sdiff = emit(IrOp::XorU32, IrType::U32, a, b);
            IrValueId rdiff = emit(IrOp::XorU32, IrType::U32, a, r);
            IrValueId ov = emit(IrOp::AndU32, IrType::U32,
                                emit(IrOp::LshrU32, IrType::U32, emit(IrOp::AndU32, IrType::U32, sdiff, rdiff), const_u32(31u)),
                                const_u32(1u));
            write_reg(IrRegFile::SCC, 0, ov);
            sets_scc = false;
        } else if (mnem_starts(m, "S_ADD")) {
            r = emit(IrOp::AddU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_SUB")) {
            r = emit(IrOp::SubU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_MIN_I32")) {
            r = emit(IrOp::MinI32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_MIN_U32")) {
            r = emit(IrOp::MinU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_MAX_I32")) {
            r = emit(IrOp::MaxI32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_MAX_U32")) {
            r = emit(IrOp::MaxU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_CSELECT")) {
            IrValueId scc = read_reg(IrRegFile::SCC, 0);
            r = emit(IrOp::SelectU32, IrType::U32, scc, a, b);
            if (mnem_eq(m, "S_CSELECT_B64") && inst.dst.kind == Rdna2Operand::Kind::SGPR) {
                auto read_hi = [&](const Rdna2Operand& op) -> IrValueId {
                    if (op.kind == Rdna2Operand::Kind::SGPR) {
                        return read_reg(IrRegFile::SGPR, op.reg + 1u);
                    }
                    if (op.kind == Rdna2Operand::Kind::InlineInt ||
                        op.kind == Rdna2Operand::Kind::Literal32) {
                        return const_u32((op.literal & 0x80000000u) ? 0xFFFFFFFFu : 0u);
                    }
                    return const_u32(0u);
                };
                IrValueId r_hi = emit(IrOp::SelectU32, IrType::U32, scc, read_hi(inst.src[0]), read_hi(inst.src[1]));
                write_reg(IrRegFile::SGPR, inst.dst.reg + 1u, r_hi);
            }
            sets_scc = false;
        } else if (mnem_eq(m, "S_ANDN2_B64")) {
            IrValueId a_b = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, a, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            IrValueId b_b = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, b, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            r = emit(IrOp::AndU32, IrType::U32, a_b, emit(IrOp::XorU32, IrType::U32, b_b, const_u32(1u)));
        } else if (mnem_starts(m, "S_ANDN2")) {
            IrValueId nb = emit(IrOp::NotU32, IrType::U32, b);
            r = emit(IrOp::AndU32, IrType::U32, a, nb);
        } else if (mnem_starts(m, "S_AND")) {
            r = emit(IrOp::AndU32, IrType::U32, a, b);
        } else if (mnem_eq(m, "S_ORN2_B64")) {
            IrValueId a_b = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, a, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            IrValueId b_b = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, b, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            r = emit(IrOp::OrU32, IrType::U32, a_b, emit(IrOp::XorU32, IrType::U32, b_b, const_u32(1u)));
        } else if (mnem_starts(m, "S_ORN2")) {
            IrValueId nb = emit(IrOp::NotU32, IrType::U32, b);
            r = emit(IrOp::OrU32, IrType::U32, a, nb);
        } else if (mnem_starts(m, "S_OR")) {
            r = emit(IrOp::OrU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_XOR")) {
            r = emit(IrOp::XorU32, IrType::U32, a, b);
        } else if (mnem_eq(m, "S_LSHL1_ADD_U32") || mnem_eq(m, "S_LSHL2_ADD_U32") ||
                   mnem_eq(m, "S_LSHL3_ADD_U32") || mnem_eq(m, "S_LSHL4_ADD_U32")) {
            const uint32_t sh_n = static_cast<uint32_t>(m[6] - '0');
            IrValueId sh = emit(IrOp::ShlU32, IrType::U32, a, const_u32(sh_n));
            r = emit(IrOp::AddU32, IrType::U32, sh, b);
            IrValueId ov_sh = emit(IrOp::SelectU32, IrType::U32,
                                   emit(IrOp::CmpNeU32, IrType::Bool,
                                        emit(IrOp::LshrU32, IrType::U32, a, const_u32(32u - sh_n)),
                                        const_u32(0u)),
                                   const_u32(1u), const_u32(0u));
            IrValueId ov_add = emit(IrOp::SelectU32, IrType::U32,
                                    emit(IrOp::CmpLtU32, IrType::Bool, r, b),
                                    const_u32(1u), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, emit(IrOp::OrU32, IrType::U32, ov_sh, ov_add));
            sets_scc = false;
        } else if (mnem_eq(m, "S_LSHL_B64") || mnem_eq(m, "S_LSHR_B64") || mnem_eq(m, "S_ASHR_I64")) {
            auto read_hi64 = [&](const Rdna2Operand& op) -> IrValueId {
                if (op.kind == Rdna2Operand::Kind::SGPR) {
                    return read_reg(IrRegFile::SGPR, op.reg + 1u);
                }
                if (op.kind == Rdna2Operand::Kind::InlineInt ||
                    op.kind == Rdna2Operand::Kind::Literal32) {
                    return const_u32((op.literal & 0x80000000u) ? 0xFFFFFFFFu : 0u);
                }
                if (op.kind == Rdna2Operand::Kind::Special) {
                    return const_u32(0u);
                }
                return const_u32(0u);
            };
            IrValueId lo = a;
            IrValueId hi = read_hi64(inst.src[0]);
            IrValueId sh = emit(IrOp::AndU32, IrType::U32, b, const_u32(63u));
            IrValueId ge32 = emit(IrOp::CmpGeU32, IrType::Bool, sh, const_u32(32u));
            IrValueId sh32 = emit(IrOp::AndU32, IrType::U32, sh, const_u32(31u));
            IrValueId nz = emit(IrOp::CmpNeU32, IrType::Bool, sh32, const_u32(0u));
            IrValueId res_lo = lo;
            IrValueId res_hi = hi;
            if (mnem_eq(m, "S_LSHL_B64")) {
                IrValueId carry = emit(IrOp::SelectU32, IrType::U32, nz,
                                       emit(IrOp::LshrU32, IrType::U32, lo, emit(IrOp::SubU32, IrType::U32, const_u32(32u), sh32)),
                                       const_u32(0u));
                IrValueId hi_lt = emit(IrOp::OrU32, IrType::U32, emit(IrOp::ShlU32, IrType::U32, hi, sh32), carry);
                IrValueId hi_ge = emit(IrOp::ShlU32, IrType::U32, lo, sh32);
                res_lo = emit(IrOp::SelectU32, IrType::U32, ge32, const_u32(0u), emit(IrOp::ShlU32, IrType::U32, lo, sh32));
                res_hi = emit(IrOp::SelectU32, IrType::U32, ge32, hi_ge, hi_lt);
            } else if (mnem_eq(m, "S_LSHR_B64")) {
                IrValueId carry = emit(IrOp::SelectU32, IrType::U32, nz,
                                       emit(IrOp::ShlU32, IrType::U32, hi, emit(IrOp::SubU32, IrType::U32, const_u32(32u), sh32)),
                                       const_u32(0u));
                IrValueId lo_lt = emit(IrOp::OrU32, IrType::U32, emit(IrOp::LshrU32, IrType::U32, lo, sh32), carry);
                IrValueId lo_ge = emit(IrOp::LshrU32, IrType::U32, hi, sh32);
                res_lo = emit(IrOp::SelectU32, IrType::U32, ge32, lo_ge, lo_lt);
                res_hi = emit(IrOp::SelectU32, IrType::U32, ge32, const_u32(0u), emit(IrOp::LshrU32, IrType::U32, hi, sh32));
            } else {
                IrValueId hi_sign = emit(IrOp::AshrI32, IrType::U32, hi, const_u32(31u));
                IrValueId carry = emit(IrOp::SelectU32, IrType::U32, nz,
                                       emit(IrOp::ShlU32, IrType::U32, hi, emit(IrOp::SubU32, IrType::U32, const_u32(32u), sh32)),
                                       const_u32(0u));
                IrValueId lo_lt = emit(IrOp::OrU32, IrType::U32, emit(IrOp::LshrU32, IrType::U32, lo, sh32), carry);
                IrValueId lo_ge = emit(IrOp::AshrI32, IrType::U32, hi, sh32);
                res_lo = emit(IrOp::SelectU32, IrType::U32, ge32, lo_ge, lo_lt);
                res_hi = emit(IrOp::SelectU32, IrType::U32, ge32, hi_sign, emit(IrOp::AshrI32, IrType::U32, hi, sh32));
            }
            write_operand_u32(inst.dst, res_lo);
            if (inst.dst.kind == Rdna2Operand::Kind::SGPR) {
                write_reg(IrRegFile::SGPR, inst.dst.reg + 1u, res_hi);
            }
            IrValueId nz64 = emit(IrOp::CmpNeU32, IrType::Bool, emit(IrOp::OrU32, IrType::U32, res_lo, res_hi), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, emit(IrOp::SelectU32, IrType::U32, nz64, const_u32(1u), const_u32(0u)));
            ++prog_.lifted_inst_count;
            return;
        } else if (mnem_starts(m, "S_LSHL")) {
            r = emit(IrOp::ShlU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_LSHR")) {
            r = emit(IrOp::LshrU32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_ASHR")) {
            r = emit(IrOp::AshrI32, IrType::U32, a, b);
        } else if (mnem_starts(m, "S_MUL_HI_U32")) {
            r = emit(IrOp::MulHiU32, IrType::U32, a, b);
            sets_scc = false;
        } else if (mnem_starts(m, "S_MUL_HI_I32")) {
            r = emit(IrOp::MulHiI32, IrType::U32, a, b);
            sets_scc = false;
        } else if (mnem_starts(m, "S_MUL")) {
            r = emit(IrOp::MulI32, IrType::U32, a, b);
            sets_scc = false;
        } else if (mnem_starts(m, "S_BFE_U32")) {
            IrValueId off    = emit(IrOp::AndU32, IrType::U32, b, const_u32(0x1Fu));
            IrValueId wid_sh = emit(IrOp::LshrU32, IrType::U32, b, const_u32(16u));
            IrValueId wid    = emit(IrOp::AndU32, IrType::U32, wid_sh, const_u32(0x7Fu));
            r = emit(IrOp::BfeU32, IrType::U32, a, off, wid);
        } else if (mnem_starts(m, "S_BFE_I32")) {
            IrValueId off    = emit(IrOp::AndU32, IrType::U32, b, const_u32(0x1Fu));
            IrValueId wid_sh = emit(IrOp::LshrU32, IrType::U32, b, const_u32(16u));
            IrValueId wid    = emit(IrOp::AndU32, IrType::U32, wid_sh, const_u32(0x7Fu));
            r = emit(IrOp::BfeI32, IrType::U32, a, off, wid);
        } else if (mnem_starts(m, "S_BFM_B32")) {
            // S_BFM_B32 sdst, ssrc0(offset), ssrc1(width): mask = ((1<<width)-1) << offset
            IrValueId off = emit(IrOp::AndU32, IrType::U32, a, const_u32(0x1Fu));
            IrValueId one = const_u32(1u);
            IrValueId width = emit(IrOp::AndU32, IrType::U32, b, const_u32(0x1Fu));
            IrValueId sh = emit(IrOp::ShlU32, IrType::U32, one, width);
            IrValueId bits = emit(IrOp::SubU32, IrType::U32, sh, one);
            r = emit(IrOp::ShlU32, IrType::U32, bits, off);
        } else if (mnem_starts(m, "S_BFM_B64")) {
            // S_BFM_B64 sdst[2], ssrc0(width), ssrc1(offset)
            IrValueId wid = emit(IrOp::AndU32, IrType::U32, a, const_u32(0x3Fu));
            IrValueId off = emit(IrOp::AndU32, IrType::U32, b, const_u32(0x3Fu));
            IrValueId ge32 = emit(IrOp::CmpGeU32, IrType::Bool, wid, const_u32(32u));
            IrValueId lo_w = emit(IrOp::SubU32, IrType::U32, emit(IrOp::ShlU32, IrType::U32, const_u32(1u), wid), const_u32(1u));
            IrValueId base_lo = emit(IrOp::SelectU32, IrType::U32, ge32, const_u32(0xFFFFFFFFu), lo_w);
            IrValueId off_ge32 = emit(IrOp::CmpGeU32, IrType::Bool, off, const_u32(32u));
            IrValueId lo_res = emit(IrOp::SelectU32, IrType::U32, off_ge32, const_u32(0u),
                                    emit(IrOp::ShlU32, IrType::U32, base_lo, off));
            if (inst.dst.kind == Rdna2Operand::Kind::SGPR) {
                IrValueId hi_w_sub = emit(IrOp::SubU32, IrType::U32, wid, const_u32(32u));
                IrValueId hi_bits = emit(IrOp::SubU32, IrType::U32, emit(IrOp::ShlU32, IrType::U32, const_u32(1u), hi_w_sub), const_u32(1u));
                IrValueId base_hi = emit(IrOp::SelectU32, IrType::U32, ge32, hi_bits, const_u32(0u));
                IrValueId hi_sh = emit(IrOp::ShlU32, IrType::U32, base_hi, off);
                IrValueId inv_off = emit(IrOp::SubU32, IrType::U32, const_u32(32u), off);
                IrValueId off_nz = emit(IrOp::CmpNeU32, IrType::Bool, off, const_u32(0u));
                IrValueId spill = emit(IrOp::SelectU32, IrType::U32, off_nz,
                                       emit(IrOp::LshrU32, IrType::U32, base_lo, inv_off), const_u32(0u));
                IrValueId hi_lt32 = emit(IrOp::OrU32, IrType::U32, hi_sh, spill);
                IrValueId hi_ge32 = emit(IrOp::ShlU32, IrType::U32, base_lo, emit(IrOp::SubU32, IrType::U32, off, const_u32(32u)));
                IrValueId hi_res = emit(IrOp::SelectU32, IrType::U32, off_ge32, hi_ge32, hi_lt32);
                write_reg(IrRegFile::SGPR, inst.dst.reg + 1u, hi_res);
            }
            r = lo_res;
            sets_scc = false;
        } else if (mnem_eq(m, "S_PACK_LL_B32_B16")) {
            IrValueId lo = emit(IrOp::AndU32, IrType::U32, a, const_u32(0xFFFFu));
            IrValueId hi = emit(IrOp::ShlU32, IrType::U32, b, const_u32(16u));
            r = emit(IrOp::OrU32, IrType::U32, lo, hi);
            sets_scc = false;
        } else if (mnem_eq(m, "S_PACK_LH_B32_B16")) {
            IrValueId lo = emit(IrOp::AndU32, IrType::U32, a, const_u32(0xFFFFu));
            IrValueId hi = emit(IrOp::AndU32, IrType::U32, b, const_u32(0xFFFF0000u));
            r = emit(IrOp::OrU32, IrType::U32, lo, hi);
            sets_scc = false;
        } else if (mnem_eq(m, "S_PACK_HH_B32_B16")) {
            IrValueId lo = emit(IrOp::LshrU32, IrType::U32, a, const_u32(16u));
            IrValueId hi = emit(IrOp::AndU32, IrType::U32, b, const_u32(0xFFFF0000u));
            r = emit(IrOp::OrU32, IrType::U32, lo, hi);
            sets_scc = false;
        } else if (mnem_eq(m, "S_NOR_B64") || mnem_eq(m, "S_NAND_B64") || mnem_eq(m, "S_XNOR_B64")) {
            IrValueId a_b = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, a, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            IrValueId b_b = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, b, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            IrValueId comb = mnem_eq(m, "S_NOR_B64") ? emit(IrOp::OrU32, IrType::U32, a_b, b_b)
                           : mnem_eq(m, "S_NAND_B64") ? emit(IrOp::AndU32, IrType::U32, a_b, b_b)
                           : emit(IrOp::XorU32, IrType::U32, a_b, b_b);
            r = emit(IrOp::XorU32, IrType::U32, comb, const_u32(1u));
        } else if (mnem_starts(m, "S_NOR_")) {
            r = emit(IrOp::NotU32, IrType::U32, emit(IrOp::OrU32, IrType::U32, a, b));
        } else if (mnem_starts(m, "S_NAND_")) {
            r = emit(IrOp::NotU32, IrType::U32, emit(IrOp::AndU32, IrType::U32, a, b));
        } else if (mnem_starts(m, "S_XNOR_")) {
            r = emit(IrOp::NotU32, IrType::U32, emit(IrOp::XorU32, IrType::U32, a, b));
        } else if (mnem_eq(m, "S_ABSDIFF_I32")) {
            IrValueId d1 = emit(IrOp::SubU32, IrType::U32, a, b);
            IrValueId d2 = emit(IrOp::SubU32, IrType::U32, b, a);
            r = emit(IrOp::MaxI32, IrType::U32, d1, d2);
        } else {
            record_audit_fallback("SOP2_FB", m);
            sets_scc = false;
        }

        const bool dst_is_exec = (inst.dst.kind == Rdna2Operand::Kind::Special &&
                                  (inst.dst.reg == 126u || inst.dst.reg == 127u));
        if (dst_is_exec && (mnem_starts(m, "S_ANDN2") || mnem_starts(m, "S_AND") ||
                            mnem_starts(m, "S_ORN2") || mnem_starts(m, "S_OR") ||
                            mnem_starts(m, "S_XOR") || mnem_starts(m, "S_NOR_") ||
                            mnem_starts(m, "S_NAND_") || mnem_starts(m, "S_XNOR_"))) {
            IrValueId a_b = emit(IrOp::SelectU32, IrType::U32,
                                 emit(IrOp::CmpNeU32, IrType::Bool, a, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            IrValueId b_b = emit(IrOp::SelectU32, IrType::U32,
                                 emit(IrOp::CmpNeU32, IrType::Bool, b, const_u32(0u)),
                                 const_u32(1u), const_u32(0u));
            if (mnem_starts(m, "S_ANDN2")) {
                r = emit(IrOp::AndU32, IrType::U32, a_b, emit(IrOp::XorU32, IrType::U32, b_b, const_u32(1u)));
            } else if (mnem_starts(m, "S_AND")) {
                r = emit(IrOp::AndU32, IrType::U32, a_b, b_b);
            } else if (mnem_starts(m, "S_ORN2")) {
                r = emit(IrOp::OrU32, IrType::U32, a_b, emit(IrOp::XorU32, IrType::U32, b_b, const_u32(1u)));
            } else if (mnem_starts(m, "S_OR")) {
                r = emit(IrOp::OrU32, IrType::U32, a_b, b_b);
            } else if (mnem_starts(m, "S_NOR_")) {
                r = emit(IrOp::XorU32, IrType::U32, emit(IrOp::OrU32, IrType::U32, a_b, b_b), const_u32(1u));
            } else if (mnem_starts(m, "S_NAND_")) {
                r = emit(IrOp::XorU32, IrType::U32, emit(IrOp::AndU32, IrType::U32, a_b, b_b), const_u32(1u));
            } else if (mnem_starts(m, "S_XNOR_")) {
                r = emit(IrOp::XorU32, IrType::U32, emit(IrOp::XorU32, IrType::U32, a_b, b_b), const_u32(1u));
            } else {
                r = emit(IrOp::XorU32, IrType::U32, a_b, b_b);
            }
            write_reg(IrRegFile::EXEC, 0, r);
            write_reg(IrRegFile::SCC, 0, r);
            ++prog_.lifted_inst_count;
            return;
        }
        write_operand_u32(inst.dst, r);
        if (sets_scc) {
            IrValueId nz = emit(IrOp::CmpNeU32, IrType::Bool, r, const_u32(0u));
            IrValueId scc_val = emit(IrOp::SelectU32, IrType::U32, nz, const_u32(1u), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, scc_val);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_sopc(const Rdna2Instruction& inst, const char* m) {
        IrValueId a = read_operand_u32(inst.src[0]);
        IrValueId b = read_operand_u32(inst.src[1]);
        if (mnem_eq(m, "S_BITCMP0_B32") || mnem_eq(m, "S_BITCMP1_B32")) {
            // RDNA2 ISA: S_BITCMP{0,1}_B32 ssrc0(bit_idx), ssrc1(val) -> WAIT: check AMD GFX10 operand order!
            // AMD GFX10 SOPC: ssrc0 = data, ssrc1 = bit_idx (bit = (ssrc0 >> (ssrc1 & 31)) & 1)
            IrValueId sh  = emit(IrOp::AndU32, IrType::U32, b, const_u32(31u));
            IrValueId shifted = emit(IrOp::LshrU32, IrType::U32, a, sh);
            IrValueId bit = emit(IrOp::AndU32, IrType::U32, shifted, const_u32(1u));
            IrOp cmp = mnem_eq(m, "S_BITCMP0_B32") ? IrOp::CmpEqU32 : IrOp::CmpNeU32;
            IrValueId c = emit(cmp, IrType::Bool, bit, const_u32(0u));
            IrValueId scc = emit(IrOp::SelectU32, IrType::U32, c, const_u32(1u), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, scc);
            ++prog_.lifted_inst_count;
            return;
        }
        if (mnem_eq(m, "S_BITCMP0_B64") || mnem_eq(m, "S_BITCMP1_B64")) {
            IrValueId a_hi = (inst.src[0].kind == Rdna2Operand::Kind::SGPR)
                ? read_reg(IrRegFile::SGPR, inst.src[0].reg + 1u)
                : const_u32(0u);
            IrValueId idx64 = emit(IrOp::AndU32, IrType::U32, b, const_u32(63u));
            IrValueId is_hi = emit(IrOp::CmpGeU32, IrType::Bool, idx64, const_u32(32u));
            IrValueId word  = emit(IrOp::SelectU32, IrType::U32, is_hi, a_hi, a);
            IrValueId sh    = emit(IrOp::AndU32, IrType::U32, b, const_u32(31u));
            IrValueId bit   = emit(IrOp::AndU32, IrType::U32, emit(IrOp::LshrU32, IrType::U32, word, sh), const_u32(1u));
            IrOp cmp = mnem_eq(m, "S_BITCMP0_B64") ? IrOp::CmpEqU32 : IrOp::CmpNeU32;
            IrValueId c = emit(cmp, IrType::Bool, bit, const_u32(0u));
            IrValueId scc = emit(IrOp::SelectU32, IrType::U32, c, const_u32(1u), const_u32(0u));
            write_reg(IrRegFile::SCC, 0, scc);
            ++prog_.lifted_inst_count;
            return;
        }
        IrOp cmp = IrOp::CmpEqU32;
        if (mnem_contains(m, "_EQ_"))      cmp = IrOp::CmpEqU32;
        else if (mnem_contains(m, "_LG_")) cmp = IrOp::CmpNeU32;
        else if (mnem_contains(m, "_GT_I")) cmp = IrOp::CmpGtI32;
        else if (mnem_contains(m, "_GE_I")) cmp = IrOp::CmpGeI32;
        else if (mnem_contains(m, "_LT_I")) cmp = IrOp::CmpLtI32;
        else if (mnem_contains(m, "_LE_I")) cmp = IrOp::CmpLeI32;
        else if (mnem_contains(m, "_GT_U")) cmp = IrOp::CmpGtU32;
        else if (mnem_contains(m, "_GE_U")) cmp = IrOp::CmpGeU32;
        else if (mnem_contains(m, "_LT_U")) cmp = IrOp::CmpLtU32;
        else if (mnem_contains(m, "_LE_U")) cmp = IrOp::CmpLeU32;
        else record_audit_fallback("SOPC_FB", m);
        IrValueId c = emit(cmp, IrType::Bool, a, b);
        IrValueId scc = emit(IrOp::SelectU32, IrType::U32, c, const_u32(1u), const_u32(0u));
        write_reg(IrRegFile::SCC, 0, scc);
        ++prog_.lifted_inst_count;
    }

    void lower_sopk(const Rdna2Instruction& inst, const char* m) {
        const int32_t  simm = static_cast<int16_t>(inst.extra0 & 0xFFFFu);
        const uint32_t uimm = inst.extra0 & 0xFFFFu;
        IrValueId imm  = const_u32(static_cast<uint32_t>(simm));
        if (mnem_starts(m, "S_MOVK")) {
            write_operand_u32(inst.dst, imm);
        } else if (mnem_starts(m, "S_CMOVK")) {
            IrValueId cur = read_operand_u32(inst.dst);
            IrValueId scc = read_reg(IrRegFile::SCC, 0);
            write_operand_u32(inst.dst, emit(IrOp::SelectU32, IrType::U32, scc, imm, cur));
        } else if (mnem_starts(m, "S_ADDK")) {
            IrValueId cur = read_operand_u32(inst.dst);
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32, cur, imm));
        } else if (mnem_starts(m, "S_MULK")) {
            IrValueId cur = read_operand_u32(inst.dst);
            write_operand_u32(inst.dst, emit(IrOp::MulI32, IrType::U32, cur, imm));
        } else if (mnem_starts(m, "S_CMPK")) {
            IrValueId cur = read_operand_u32(inst.dst);
            const bool is_u32 = mnem_contains(m, "_U32");
            IrValueId rhs = is_u32 ? const_u32(uimm) : imm;
            IrOp cmp = IrOp::CmpEqU32;
            if (mnem_contains(m, "_EQ_"))      cmp = IrOp::CmpEqU32;
            else if (mnem_contains(m, "_LG_")) cmp = IrOp::CmpNeU32;
            else if (mnem_contains(m, "_GT_I")) cmp = IrOp::CmpGtI32;
            else if (mnem_contains(m, "_GE_I")) cmp = IrOp::CmpGeI32;
            else if (mnem_contains(m, "_LT_I")) cmp = IrOp::CmpLtI32;
            else if (mnem_contains(m, "_LE_I")) cmp = IrOp::CmpLeI32;
            else if (mnem_contains(m, "_GT_U")) cmp = IrOp::CmpGtU32;
            else if (mnem_contains(m, "_GE_U")) cmp = IrOp::CmpGeU32;
            else if (mnem_contains(m, "_LT_U")) cmp = IrOp::CmpLtU32;
            else if (mnem_contains(m, "_LE_U")) cmp = IrOp::CmpLeU32;
            else record_audit_fallback("SOPK_CMPK_FB", m);
            IrValueId c = emit(cmp, IrType::Bool, cur, rhs);
            write_reg(IrRegFile::SCC, 0, emit(IrOp::SelectU32, IrType::U32, c, const_u32(1u), const_u32(0u)));
        } else if (mnem_starts(m, "S_WAITCNT") || mnem_starts(m, "S_SETREG")) {
            // Hardware wait/mode hint; no-op in SM 6.6 IR
        } else {
            record_audit_fallback("SOPK_FB", m);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_vop1(const Rdna2Instruction& inst, const char* m,
                    bool vop3_abs0 = false, bool vop3_neg0 = false,
                    bool vop3_clamp = false, uint32_t vop3_omod = 0u) {
        if (mnem_eq(m, "V_NOP")) {
            ++prog_.lifted_inst_count;
            return;
        }
        if (inst.is_sdwa) {
            const bool is_float = mnem_contains(m, "_F32") || mnem_contains(m, "_F16");
            const bool clamp = ((inst.extra1 >> 13) & 1u) != 0u;
            IrValueId r = kInvalidIrValue;
            if (mnem_eq(m, "V_MOV_B32")) {
                write_sdwa_u32(inst, read_sdwa_src_u32(inst, 0u), false, false);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_F32_U32")) {
                write_sdwa_u32(inst, emit(IrOp::U32ToF32, IrType::F32, read_sdwa_src_u32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_F32_I32")) {
                write_sdwa_u32(inst, emit(IrOp::I32ToF32, IrType::F32, read_sdwa_src_u32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_I32_F32")) {
                write_sdwa_u32(inst, emit(IrOp::F32ToI32, IrType::U32, read_sdwa_src_f32(inst, 0u)), false, false);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_U32_F32")) {
                write_sdwa_u32(inst, emit(IrOp::F32ToU32, IrType::U32, read_sdwa_src_f32(inst, 0u)), false, false);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_NOT_B32")) {
                write_sdwa_u32(inst, emit(IrOp::NotU32, IrType::U32, read_sdwa_src_u32(inst, 0u)), false, false);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_FRACT_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FFract, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_FLOOR_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FFloor, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CEIL_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FCeil, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_TRUNC_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FTrunc, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_RNDNE_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FRndne, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_RCP_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FRcp, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_SQRT_F32")) {
                write_sdwa_u32(inst, emit(IrOp::FSqrt, IrType::F32, read_sdwa_src_f32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_F32_F16")) {
                write_sdwa_u32(inst, emit(IrOp::F16ToF32, IrType::F32, read_sdwa_src_u32(inst, 0u)), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_F16_F32")) {
                write_sdwa_u32(inst, emit(IrOp::F32ToF16, IrType::U32, read_sdwa_src_f32(inst, 0u)), false, false);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_CVT_F32_UBYTE0")) {
                IrValueId b0 = emit(IrOp::AndU32, IrType::U32, read_sdwa_src_u32(inst, 0u), const_u32(0xFFu));
                write_sdwa_u32(inst, emit(IrOp::U32ToF32, IrType::F32, b0), true, clamp);
                ++prog_.lifted_inst_count;
                return;
            } else if (mnem_eq(m, "V_BFREV_B32")) {
                write_sdwa_u32(inst, emit(IrOp::BitRevU32, IrType::U32, read_sdwa_src_u32(inst, 0u)), false, false);
                ++prog_.lifted_inst_count;
                return;
            }
            // Generic SDWA fallback: still honour source selection and destination merge.
            record_audit_fallback("VOP1_SDWA_FB", m);
            r = is_float ? read_sdwa_src_f32(inst, 0u) : read_sdwa_src_u32(inst, 0u);
            write_sdwa_u32(inst, r, is_float, clamp);
            ++prog_.lifted_inst_count;
            return;
        }
        if (mnem_eq(m, "V_MOV_B32")) {
            write_operand_u32(inst.dst, read_operand_u32(inst.src[0]));
        } else if (mnem_eq(m, "V_READFIRSTLANE_B32")) {
            IrValueId v = read_operand_u32(inst.src[0]);
            write_operand_u32(inst.dst, emit(IrOp::WaveReadFirstLane, IrType::U32, v));
        } else if (mnem_eq(m, "V_CVT_F32_I32")) {
            write_operand_f32(inst.dst, emit(IrOp::I32ToF32, IrType::F32, read_operand_u32(inst.src[0])), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CVT_F32_U32")) {
            write_operand_f32(inst.dst, emit(IrOp::U32ToF32, IrType::F32, read_operand_u32(inst.src[0])), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CVT_I32_F32")) {
            write_operand_u32(inst.dst, emit(IrOp::F32ToI32, IrType::U32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)));
        } else if (mnem_eq(m, "V_CVT_U32_F32")) {
            write_operand_u32(inst.dst, emit(IrOp::F32ToU32, IrType::U32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)));
        } else if (mnem_eq(m, "V_CVT_F32_F16")) {
            write_operand_f32(inst.dst, emit(IrOp::F16ToF32, IrType::F32, read_operand_u32(inst.src[0])), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CVT_F16_F32")) {
            write_operand_u32(inst.dst, emit(IrOp::F32ToF16, IrType::U32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)));
        } else if (mnem_eq(m, "V_FRACT_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FFract, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_TRUNC_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FTrunc, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CEIL_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FCeil, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_RNDNE_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FRndne, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_FLOOR_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FFloor, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_EXP_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FExp2, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_LOG_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FLog2, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_RCP_F32") || mnem_eq(m, "V_RCP_IFLAG_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FRcp, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_RSQ_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FRsq, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_SQRT_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FSqrt, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_SIN_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FSin, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_COS_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FCos, IrType::F32, read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_NOT_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::NotU32, IrType::U32, read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_BFREV_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::BitRevU32, IrType::U32, read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_FFBH_U32") || mnem_eq(m, "V_FFBH_I32")) {
            write_operand_u32(inst.dst, emit(IrOp::FirstBitHiU32, IrType::U32, read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_FFBL_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::FirstBitLoU32, IrType::U32, read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_CVT_F32_UBYTE0")) {
            IrValueId b0 = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(0xFFu));
            write_operand_f32(inst.dst, emit(IrOp::U32ToF32, IrType::F32, b0), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CVT_F32_UBYTE1")) {
            IrValueId b1 = emit(IrOp::AndU32, IrType::U32, emit(IrOp::LshrU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(8u)), const_u32(0xFFu));
            write_operand_f32(inst.dst, emit(IrOp::U32ToF32, IrType::F32, b1), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CVT_F32_UBYTE2")) {
            IrValueId b2 = emit(IrOp::AndU32, IrType::U32, emit(IrOp::LshrU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(16u)), const_u32(0xFFu));
            write_operand_f32(inst.dst, emit(IrOp::U32ToF32, IrType::F32, b2), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_CVT_F32_UBYTE3")) {
            IrValueId b3 = emit(IrOp::LshrU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(24u));
            write_operand_f32(inst.dst, emit(IrOp::U32ToF32, IrType::F32, b3), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_SWAP_B32")) {
            IrValueId v_dst = read_operand_u32(inst.dst);
            IrValueId v_src = read_operand_u32(inst.src[0]);
            write_operand_u32(inst.dst, v_src);
            write_operand_u32(inst.src[0], v_dst);
        } else if (mnem_eq(m, "V_SAT_PK_U8_I16")) {
            record_audit_fallback("VOP1_STUB", m);
            write_operand_u32(inst.dst, read_operand_u32(inst.src[0]));
        } else {
            record_audit_fallback("VOP1_FB", m);
            write_operand_u32(inst.dst, read_operand_u32(inst.src[0]));
        }
        ++prog_.lifted_inst_count;
    }

    void lower_vop2(const Rdna2Instruction& inst, const char* m,
                    bool vop3_abs0 = false, bool vop3_abs1 = false,
                    bool vop3_neg0 = false, bool vop3_neg1 = false,
                    bool vop3_clamp = false, uint32_t vop3_omod = 0u) {
        if (inst.is_sdwa) {
            const bool is_float = mnem_contains(m, "_F32");
            const bool clamp = ((inst.extra1 >> 13) & 1u) != 0u;
            if (is_float) {
                IrValueId a = read_sdwa_src_f32(inst, 0u);
                IrValueId b = read_sdwa_src_f32(inst, 1u);
                IrValueId r = kInvalidIrValue;
                if (mnem_eq(m, "V_ADD_F32")) r = emit(IrOp::FAdd, IrType::F32, a, b);
                else if (mnem_eq(m, "V_SUB_F32")) r = emit(IrOp::FSub, IrType::F32, a, b);
                else if (mnem_eq(m, "V_SUBREV_F32")) r = emit(IrOp::FSub, IrType::F32, b, a);
                else if (mnem_eq(m, "V_MUL_F32") || mnem_eq(m, "V_MUL_LEGACY_F32")) r = emit(IrOp::FMul, IrType::F32, a, b);
                else if (mnem_eq(m, "V_MIN_F32")) r = emit(IrOp::FMin, IrType::F32, a, b);
                else if (mnem_eq(m, "V_MAX_F32")) r = emit(IrOp::FMax, IrType::F32, a, b);
                else if (mnem_eq(m, "V_FMAC_F32") || mnem_eq(m, "V_MAC_F32")) {
                    r = emit(IrOp::FFma, IrType::F32, a, b, read_operand_f32(inst.dst));
                } else { record_audit_fallback("VOP2_SDWA_F_FB", m); r = a; }
                write_sdwa_u32(inst, r, true, clamp);
            } else {
                IrValueId a = read_sdwa_src_u32(inst, 0u);
                IrValueId b = read_sdwa_src_u32(inst, 1u);
                IrValueId r = kInvalidIrValue;
                if (mnem_starts(m, "V_ADD_NC_U32")) r = emit(IrOp::AddU32, IrType::U32, a, b);
                else if (mnem_starts(m, "V_SUB_NC_U32")) r = emit(IrOp::SubU32, IrType::U32, a, b);
                else if (mnem_starts(m, "V_SUBREV_NC_U32")) r = emit(IrOp::SubU32, IrType::U32, b, a);
                else if (mnem_eq(m, "V_AND_B32")) r = emit(IrOp::AndU32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_OR_B32")) r = emit(IrOp::OrU32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_XOR_B32")) r = emit(IrOp::XorU32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_LSHLREV_B32")) r = emit(IrOp::ShlU32, IrType::U32, b, a);
                else if (mnem_eq(m, "V_LSHRREV_B32")) r = emit(IrOp::LshrU32, IrType::U32, b, a);
                else if (mnem_eq(m, "V_ASHRREV_I32")) r = emit(IrOp::AshrI32, IrType::U32, b, a);
                else if (mnem_eq(m, "V_MIN_I32")) r = emit(IrOp::MinI32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_MAX_I32")) r = emit(IrOp::MaxI32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_MIN_U32")) r = emit(IrOp::MinU32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_MAX_U32")) r = emit(IrOp::MaxU32, IrType::U32, a, b);
                else if (mnem_eq(m, "V_MUL_I32_I24") || mnem_eq(m, "V_MUL_U32_U24")) r = emit(IrOp::MulU24, IrType::U32, a, b);
                else if (mnem_eq(m, "V_CNDMASK_B32")) {
                    IrValueId vcc = read_reg(IrRegFile::VCC, 0);
                    r = emit(IrOp::SelectU32, IrType::U32, vcc, b, a);
                }
                else { record_audit_fallback("VOP2_SDWA_I_FB", m); r = a; }
                write_sdwa_u32(inst, r, false, false);
            }
            ++prog_.lifted_inst_count;
            return;
        }
        if (mnem_eq(m, "V_CNDMASK_B32")) {
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId vcc = read_reg(IrRegFile::VCC, 0);
            write_operand_u32(inst.dst, emit(IrOp::SelectU32, IrType::U32, vcc, b, a));
        } else if (mnem_eq(m, "V_ADD_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FAdd, IrType::F32,
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0),
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_SUB_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FSub, IrType::F32,
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0),
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_SUBREV_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FSub, IrType::F32,
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1),
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_MUL_F32") || mnem_eq(m, "V_MUL_LEGACY_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FMul, IrType::F32,
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0),
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_MIN_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FMin, IrType::F32,
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0),
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_MAX_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FMax, IrType::F32,
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0),
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1)), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_FMAC_F32") || mnem_eq(m, "V_MAC_F32")) {
            IrValueId acc = read_operand_f32(inst.dst);
            write_operand_f32(inst.dst, emit(IrOp::FFma, IrType::F32,
                read_operand_f32(inst.src[0], vop3_abs0, vop3_neg0),
                read_operand_f32(inst.src[1], vop3_abs1, vop3_neg1), acc), vop3_clamp, vop3_omod);
        } else if (mnem_eq(m, "V_FMAMK_F32") || mnem_eq(m, "V_MADMK_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FFma, IrType::F32,
                read_operand_f32(inst.src[0]), const_f32_bits(inst.extra0), read_operand_f32(inst.src[1])));
        } else if (mnem_eq(m, "V_FMAAK_F32") || mnem_eq(m, "V_MADAK_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FFma, IrType::F32,
                read_operand_f32(inst.src[0]), read_operand_f32(inst.src[1]), const_f32_bits(inst.extra0)));
        } else if (mnem_starts(m, "V_ADD_NC_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_starts(m, "V_SUB_NC_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::SubU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_starts(m, "V_SUBREV_NC_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::SubU32, IrType::U32,
                read_operand_u32(inst.src[1]), read_operand_u32(inst.src[0])));
        } else if (mnem_starts(m, "V_ADD_CO_CI")) {
            const bool is_vop3 = (inst.encoding == Rdna2Encoding::VOP3);
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId cin_raw = is_vop3 ? read_operand_u32(inst.src[2]) : read_reg(IrRegFile::VCC, 0);
            IrValueId cin = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, cin_raw, const_u32(0u)), const_u32(1u), const_u32(0u));
            IrValueId t = emit(IrOp::AddU32, IrType::U32, a, b);
            IrValueId r = emit(IrOp::AddU32, IrType::U32, t, cin);
            IrValueId c0 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, t, a), const_u32(1u), const_u32(0u));
            IrValueId c1 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, r, t), const_u32(1u), const_u32(0u));
            IrValueId cout = emit(IrOp::OrU32, IrType::U32, c0, c1);
            write_operand_u32(inst.dst, r);
            if (is_vop3) write_vop3_sdst(inst.extra0 & 0x7Fu, cout);
            else write_reg(IrRegFile::VCC, 0, cout);
        } else if (mnem_starts(m, "V_SUB_CO_CI")) {
            const bool is_vop3 = (inst.encoding == Rdna2Encoding::VOP3);
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId bin_raw = is_vop3 ? read_operand_u32(inst.src[2]) : read_reg(IrRegFile::VCC, 0);
            IrValueId bin = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, bin_raw, const_u32(0u)), const_u32(1u), const_u32(0u));
            IrValueId t = emit(IrOp::SubU32, IrType::U32, a, b);
            IrValueId r = emit(IrOp::SubU32, IrType::U32, t, bin);
            IrValueId b0 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, a, b), const_u32(1u), const_u32(0u));
            IrValueId b1 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, t, bin), const_u32(1u), const_u32(0u));
            IrValueId bout = emit(IrOp::OrU32, IrType::U32, b0, b1);
            write_operand_u32(inst.dst, r);
            if (is_vop3) write_vop3_sdst(inst.extra0 & 0x7Fu, bout);
            else write_reg(IrRegFile::VCC, 0, bout);
        } else if (mnem_starts(m, "V_SUBREV_CO_CI")) {
            const bool is_vop3 = (inst.encoding == Rdna2Encoding::VOP3);
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId bin_raw = is_vop3 ? read_operand_u32(inst.src[2]) : read_reg(IrRegFile::VCC, 0);
            IrValueId bin = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpNeU32, IrType::Bool, bin_raw, const_u32(0u)), const_u32(1u), const_u32(0u));
            IrValueId t = emit(IrOp::SubU32, IrType::U32, b, a);
            IrValueId r = emit(IrOp::SubU32, IrType::U32, t, bin);
            IrValueId b0 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, b, a), const_u32(1u), const_u32(0u));
            IrValueId b1 = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, t, bin), const_u32(1u), const_u32(0u));
            IrValueId bout = emit(IrOp::OrU32, IrType::U32, b0, b1);
            write_operand_u32(inst.dst, r);
            if (is_vop3) write_vop3_sdst(inst.extra0 & 0x7Fu, bout);
            else write_reg(IrRegFile::VCC, 0, bout);
        } else if (mnem_eq(m, "V_MUL_I32_I24") || mnem_eq(m, "V_MUL_U32_U24")) {
            write_operand_u32(inst.dst, emit(IrOp::MulU24, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MIN_I32")) {
            write_operand_u32(inst.dst, emit(IrOp::MinI32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MAX_I32")) {
            write_operand_u32(inst.dst, emit(IrOp::MaxI32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MIN_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::MinU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MAX_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::MaxU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_AND_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::AndU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_OR_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_XOR_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::XorU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_LSHLREV_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::ShlU32, IrType::U32,
                read_operand_u32(inst.src[1]), read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_LSHRREV_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::LshrU32, IrType::U32,
                read_operand_u32(inst.src[1]), read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_ASHRREV_I32")) {
            write_operand_u32(inst.dst, emit(IrOp::AshrI32, IrType::U32,
                read_operand_u32(inst.src[1]), read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_CVT_PKRTZ_F16_F32")) {
            write_operand_u32(inst.dst, emit(IrOp::PackHalf2x16, IrType::U32,
                read_operand_f32(inst.src[0]), read_operand_f32(inst.src[1])));
        } else {
            record_audit_fallback("VOP2_FB", m);
            write_operand_u32(inst.dst, read_operand_u32(inst.src[0]));
        }
        ++prog_.lifted_inst_count;
    }

    void lower_vop3(const Rdna2Instruction& inst, const char* m) {
        const bool abs0 = (inst.extra0 & 1u) != 0;
        const bool abs1 = (inst.extra0 & 2u) != 0;
        const bool abs2 = (inst.extra0 & 4u) != 0;
        const bool clamp = (inst.extra0 & 0x80u) != 0;
        const uint32_t omod = inst.extra1 & 3u;
        const uint32_t sdst = inst.extra0 & 0x7Fu;
        const bool neg0 = ((inst.extra1 >> 2) & 1u) != 0;
        const bool neg1 = ((inst.extra1 >> 3) & 1u) != 0;
        const bool neg2 = ((inst.extra1 >> 4) & 1u) != 0;

        if (mnem_starts(m, "V_CMP")) {
            lower_vopc(inst, m);
            return;
        }
        if (mnem_eq(m, "V_FMA_F32") || mnem_eq(m, "V_MAD_F32") || mnem_eq(m, "V_MAD_LEGACY_F32")) {
            IrValueId r = emit(IrOp::FFma, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1),
                read_operand_f32(inst.src[2], abs2, neg2));
            write_operand_f32(inst.dst, r, clamp, omod);
        } else if (mnem_eq(m, "V_ADD_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FAdd, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1)), clamp, omod);
        } else if (mnem_eq(m, "V_SUB_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FSub, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1)), clamp, omod);
        } else if (mnem_eq(m, "V_MUL_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FMul, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1)), clamp, omod);
        } else if (mnem_eq(m, "V_MIN3_F32")) {
            IrValueId t = emit(IrOp::FMin, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1));
            write_operand_f32(inst.dst, emit(IrOp::FMin, IrType::F32, t,
                read_operand_f32(inst.src[2], abs2, neg2)), clamp, omod);
        } else if (mnem_eq(m, "V_MAX3_F32")) {
            IrValueId t = emit(IrOp::FMax, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1));
            write_operand_f32(inst.dst, emit(IrOp::FMax, IrType::F32, t,
                read_operand_f32(inst.src[2], abs2, neg2)), clamp, omod);
        } else if (mnem_eq(m, "V_MED3_F32")) {
            IrValueId a = read_operand_f32(inst.src[0], abs0, neg0);
            IrValueId b = read_operand_f32(inst.src[1], abs1, neg1);
            IrValueId c = read_operand_f32(inst.src[2], abs2, neg2);
            IrValueId hi = emit(IrOp::FMax, IrType::F32, a, b);
            IrValueId lo = emit(IrOp::FMin, IrType::F32, a, b);
            write_operand_f32(inst.dst, emit(IrOp::FMax, IrType::F32, lo, emit(IrOp::FMin, IrType::F32, hi, c)), clamp, omod);
        } else if (mnem_eq(m, "V_MUL_LO_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::MulI32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MUL_HI_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::MulHiU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MUL_HI_I32")) {
            write_operand_u32(inst.dst, emit(IrOp::MulHiI32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MAD_U32_U24") || mnem_eq(m, "V_MAD_I32_I24")) {
            IrValueId p = emit(IrOp::MulU24, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32, p, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_BFE_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::BfeU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]), read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_BFE_I32")) {
            write_operand_u32(inst.dst, emit(IrOp::BfeI32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]), read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_BFI_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::BfiU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]), read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_AND_OR_B32")) {
            IrValueId t = emit(IrOp::AndU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_OR3_B32")) {
            IrValueId t = emit(IrOp::OrU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_ADD3_U32")) {
            IrValueId t = emit(IrOp::AddU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_LSHL_ADD_U32")) {
            IrValueId t = emit(IrOp::ShlU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_ADD_LSHL_U32")) {
            IrValueId t = emit(IrOp::AddU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::ShlU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_MBCNT_LO_U32_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::MbcntLo, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MBCNT_HI_U32_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::MbcntHi, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_BCNT_U32_B32")) {
            IrValueId cnt = emit(IrOp::CountBitsU32, IrType::U32, read_operand_u32(inst.src[0]));
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32, cnt, read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_MED3_I32")) {
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId c = read_operand_u32(inst.src[2]);
            IrValueId hi = emit(IrOp::MaxI32, IrType::U32, a, b);
            IrValueId lo = emit(IrOp::MinI32, IrType::U32, a, b);
            write_operand_u32(inst.dst, emit(IrOp::MaxI32, IrType::U32, lo, emit(IrOp::MinI32, IrType::U32, hi, c)));
        } else if (mnem_eq(m, "V_MED3_U32")) {
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId c = read_operand_u32(inst.src[2]);
            IrValueId hi = emit(IrOp::MaxU32, IrType::U32, a, b);
            IrValueId lo = emit(IrOp::MinU32, IrType::U32, a, b);
            write_operand_u32(inst.dst, emit(IrOp::MaxU32, IrType::U32, lo, emit(IrOp::MinU32, IrType::U32, hi, c)));
        } else if (mnem_eq(m, "V_MIN3_U32")) {
            IrValueId t = emit(IrOp::MinU32, IrType::U32, read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::MinU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_MAX3_U32")) {
            IrValueId t = emit(IrOp::MaxU32, IrType::U32, read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::MaxU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_MUL_DX9_ZERO_F32")) {
            write_operand_f32(inst.dst, emit(IrOp::FMul, IrType::F32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1)), clamp, omod);
        } else if (mnem_eq(m, "V_MAD_U32_U16") || mnem_eq(m, "V_MAD_I32_I16")) {
            IrValueId a = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(0xFFFFu));
            IrValueId b = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[1]), const_u32(0xFFFFu));
            IrValueId p = emit(IrOp::MulI32, IrType::U32, a, b);
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32, p, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_BFM_B32")) {
            IrValueId wid = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(0x1Fu));
            IrValueId off = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[1]), const_u32(0x1Fu));
            IrValueId bits = emit(IrOp::SubU32, IrType::U32, emit(IrOp::ShlU32, IrType::U32, const_u32(1u), wid), const_u32(1u));
            write_operand_u32(inst.dst, emit(IrOp::ShlU32, IrType::U32, bits, off));
        } else if (mnem_eq(m, "V_LSHRREV_B64")) {
            IrValueId sh = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(63u));
            IrValueId lo = read_operand_u32(inst.src[1]);
            IrValueId hi = (inst.src[1].kind == Rdna2Operand::Kind::VGPR)
                ? read_reg(IrRegFile::VGPR, inst.src[1].reg + 1u)
                : ((inst.src[1].kind == Rdna2Operand::Kind::SGPR) ? read_reg(IrRegFile::SGPR, inst.src[1].reg + 1u) : const_u32(0u));
            IrValueId ge32 = emit(IrOp::CmpGeU32, IrType::Bool, sh, const_u32(32u));
            IrValueId sh32 = emit(IrOp::AndU32, IrType::U32, sh, const_u32(31u));
            IrValueId nz = emit(IrOp::CmpNeU32, IrType::Bool, sh32, const_u32(0u));
            IrValueId carry = emit(IrOp::SelectU32, IrType::U32, nz,
                                   emit(IrOp::ShlU32, IrType::U32, hi, emit(IrOp::SubU32, IrType::U32, const_u32(32u), sh32)),
                                   const_u32(0u));
            IrValueId res_lo_lt = emit(IrOp::OrU32, IrType::U32, emit(IrOp::LshrU32, IrType::U32, lo, sh32), carry);
            IrValueId res_lo_ge = emit(IrOp::LshrU32, IrType::U32, hi, sh32);
            IrValueId res_lo = emit(IrOp::SelectU32, IrType::U32, ge32, res_lo_ge, res_lo_lt);
            IrValueId res_hi = emit(IrOp::SelectU32, IrType::U32, ge32, const_u32(0u), emit(IrOp::LshrU32, IrType::U32, hi, sh32));
            write_operand_u32(inst.dst, res_lo);
            if (inst.dst.kind == Rdna2Operand::Kind::VGPR) write_reg(IrRegFile::VGPR, inst.dst.reg + 1u, res_hi);
        } else if (mnem_eq(m, "V_LSHLREV_B64")) {
            IrValueId sh = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(63u));
            IrValueId lo = read_operand_u32(inst.src[1]);
            IrValueId hi = (inst.src[1].kind == Rdna2Operand::Kind::VGPR)
                ? read_reg(IrRegFile::VGPR, inst.src[1].reg + 1u)
                : ((inst.src[1].kind == Rdna2Operand::Kind::SGPR) ? read_reg(IrRegFile::SGPR, inst.src[1].reg + 1u) : const_u32(0u));
            IrValueId ge32 = emit(IrOp::CmpGeU32, IrType::Bool, sh, const_u32(32u));
            IrValueId sh32 = emit(IrOp::AndU32, IrType::U32, sh, const_u32(31u));
            IrValueId nz = emit(IrOp::CmpNeU32, IrType::Bool, sh32, const_u32(0u));
            IrValueId carry = emit(IrOp::SelectU32, IrType::U32, nz,
                                   emit(IrOp::LshrU32, IrType::U32, lo, emit(IrOp::SubU32, IrType::U32, const_u32(32u), sh32)),
                                   const_u32(0u));
            IrValueId res_hi_lt = emit(IrOp::OrU32, IrType::U32, emit(IrOp::ShlU32, IrType::U32, hi, sh32), carry);
            IrValueId res_hi_ge = emit(IrOp::ShlU32, IrType::U32, lo, sh32);
            IrValueId res_lo = emit(IrOp::SelectU32, IrType::U32, ge32, const_u32(0u), emit(IrOp::ShlU32, IrType::U32, lo, sh32));
            IrValueId res_hi = emit(IrOp::SelectU32, IrType::U32, ge32, res_hi_ge, res_hi_lt);
            write_operand_u32(inst.dst, res_lo);
            if (inst.dst.kind == Rdna2Operand::Kind::VGPR) write_reg(IrRegFile::VGPR, inst.dst.reg + 1u, res_hi);
        } else if (mnem_eq(m, "V_LSHL_OR_B32")) {
            IrValueId t = emit(IrOp::ShlU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]));
            write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, t, read_operand_u32(inst.src[2])));
        } else if (mnem_eq(m, "V_CNDMASK_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::SelectU32, IrType::U32,
                read_operand_u32(inst.src[2]), read_operand_u32(inst.src[1]), read_operand_u32(inst.src[0])));
        } else if (mnem_eq(m, "V_CVT_PKRTZ_F16_F32") || mnem_eq(m, "V_PK_MOV_B32")) {
            write_operand_u32(inst.dst, emit(IrOp::PackHalf2x16, IrType::U32,
                read_operand_f32(inst.src[0], abs0, neg0),
                read_operand_f32(inst.src[1], abs1, neg1)));
        } else if (mnem_eq(m, "V_PACK_B32_F16")) {
            IrValueId lo = emit(IrOp::AndU32, IrType::U32, read_operand_u32(inst.src[0]), const_u32(0xFFFFu));
            IrValueId hi = emit(IrOp::ShlU32, IrType::U32, read_operand_u32(inst.src[1]), const_u32(16u));
            write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, lo, hi));
        } else if (mnem_eq(m, "V_ADD_CO_U32")) {
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId r = emit(IrOp::AddU32, IrType::U32, a, b);
            IrValueId cout = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, r, a), const_u32(1u), const_u32(0u));
            write_operand_u32(inst.dst, r);
            write_vop3_sdst(sdst, cout);
        } else if (mnem_eq(m, "V_SUB_CO_U32")) {
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId r = emit(IrOp::SubU32, IrType::U32, a, b);
            IrValueId bout = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, a, b), const_u32(1u), const_u32(0u));
            write_operand_u32(inst.dst, r);
            write_vop3_sdst(sdst, bout);
        } else if (mnem_eq(m, "V_SUBREV_CO_U32")) {
            IrValueId a = read_operand_u32(inst.src[0]);
            IrValueId b = read_operand_u32(inst.src[1]);
            IrValueId r = emit(IrOp::SubU32, IrType::U32, b, a);
            IrValueId bout = emit(IrOp::SelectU32, IrType::U32, emit(IrOp::CmpLtU32, IrType::Bool, b, a), const_u32(1u), const_u32(0u));
            write_operand_u32(inst.dst, r);
            write_vop3_sdst(sdst, bout);
        } else if (mnem_eq(m, "V_ADD_NC_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::AddU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_SUB_NC_U32")) {
            write_operand_u32(inst.dst, emit(IrOp::SubU32, IrType::U32,
                read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
        } else if (mnem_eq(m, "V_READLANE_B32")) {
            uint32_t spill_sgpr = 0u;
            if (try_lookup_spill_sgpr(inst.src[0], inst.src[1], spill_sgpr)) {
                write_operand_u32(inst.dst, read_reg(IrRegFile::SGPR, spill_sgpr));
            } else {
                write_operand_u32(inst.dst, emit(IrOp::WaveReadLaneAt, IrType::U32,
                    read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1])));
            }
        } else if (mnem_eq(m, "V_WRITELANE_B32")) {
            uint32_t spill_sgpr = 0u;
            if (try_lookup_spill_sgpr(inst.dst, inst.src[1], spill_sgpr)) {
                write_reg(IrRegFile::SGPR, spill_sgpr, read_operand_u32(inst.src[0]));
            } else {
                emit(IrOp::WaveWriteLane, IrType::Void,
                    read_operand_u32(inst.src[0]), read_operand_u32(inst.src[1]),
                    kInvalidIrValue, kInvalidIrValue, inst.dst.reg);
            }
        } else if (mnem_eq(m, "V_MOV_B32")) {
            write_operand_u32(inst.dst, read_operand_u32(inst.src[0]));
        } else if (inst.opcode >= 384u && inst.opcode <= 511u) {
            // VOP3-encoded VOP1 ops (e.g. V_CVT_F16_F32, V_RCP_F32, etc.)
            lower_vop1(inst, m, abs0, neg0, clamp, omod);
            return;
        } else {
            // Fallback for VOP3-encoded VOP2 ops
            lower_vop2(inst, m, abs0, abs1, neg0, neg1, clamp, omod);
            return;
        }
        ++prog_.lifted_inst_count;
    }

    void lower_vop3p(const Rdna2Instruction& inst, const char* m) {
        const uint32_t neg_hi    = inst.extra0 & 0x7u;
        const uint32_t op_sel    = (inst.extra0 >> 3) & 0x7u;
        const bool     clamp     = (inst.extra0 & 0x80u) != 0u;
        const uint32_t op_sel_hi = inst.extra1 & 0x7u;
        const uint32_t neg_lo    = (inst.extra1 >> 3) & 0x7u;

        // V_FMA_MIX_F32 (32), V_FMA_MIXLO_F16 (33), V_FMA_MIXHI_F16 (34)
        if (inst.opcode == 32u || inst.opcode == 33u || inst.opcode == 34u ||
            mnem_eq(m, "V_FMA_MIX_F32") || mnem_eq(m, "V_FMA_MIXLO_F16") || mnem_eq(m, "V_FMA_MIXHI_F16")) {
            const uint32_t abs_m = neg_hi;
            const uint32_t neg_m = neg_lo;
            auto read_mix_src = [&](uint32_t k) -> IrValueId {
                const bool abs_k = (abs_m & (1u << k)) != 0u;
                const bool neg_k = (neg_m & (1u << k)) != 0u;
                if ((op_sel_hi & (1u << k)) == 0u) {
                    return read_operand_f32(inst.src[k], abs_k, neg_k);
                }
                IrValueId u = read_operand_u32(inst.src[k]);
                IrValueId f = emit(((op_sel & (1u << k)) != 0u) ? IrOp::UnpackHalfHi : IrOp::UnpackHalfLo,
                                   IrType::F32, u);
                if (abs_k) f = emit(IrOp::FAbs, IrType::F32, f);
                if (neg_k) f = emit(IrOp::FNeg, IrType::F32, f);
                return f;
            };
            IrValueId s0 = read_mix_src(0u);
            IrValueId s1 = read_mix_src(1u);
            IrValueId s2 = read_mix_src(2u);
            IrValueId r  = emit(IrOp::FFma, IrType::F32, s0, s1, s2);
            if (clamp) {
                r = emit(IrOp::FSat, IrType::F32, r);
            }
            if (inst.opcode == 32u || mnem_eq(m, "V_FMA_MIX_F32")) {
                write_operand_f32(inst.dst, r);
            } else if (inst.opcode == 33u || mnem_eq(m, "V_FMA_MIXLO_F16")) {
                IrValueId prev    = read_operand_u32(inst.dst);
                IrValueId h       = emit(IrOp::F32ToF16, IrType::U32, r);
                IrValueId hi_part = emit(IrOp::AndU32, IrType::U32, prev, const_u32(0xFFFF0000u));
                IrValueId lo_part = emit(IrOp::AndU32, IrType::U32, h, const_u32(0xFFFFu));
                write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, hi_part, lo_part));
            } else {
                IrValueId prev    = read_operand_u32(inst.dst);
                IrValueId h       = emit(IrOp::F32ToF16, IrType::U32, r);
                IrValueId lo_part = emit(IrOp::AndU32, IrType::U32, prev, const_u32(0x0000FFFFu));
                IrValueId h_mask  = emit(IrOp::AndU32, IrType::U32, h, const_u32(0xFFFFu));
                IrValueId hi_part = emit(IrOp::ShlU32, IrType::U32, h_mask, const_u32(16u));
                write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, lo_part, hi_part));
            }
            ++prog_.lifted_inst_count;
            return;
        }

        // Packed FP16 ops: V_PK_FMA_F16, V_PK_ADD_F16, V_PK_MUL_F16, V_PK_MIN_F16, V_PK_MAX_F16
        if (mnem_eq(m, "V_PK_FMA_F16") || mnem_eq(m, "V_PK_ADD_F16") ||
            mnem_eq(m, "V_PK_MUL_F16") || mnem_eq(m, "V_PK_MIN_F16") ||
            mnem_eq(m, "V_PK_MAX_F16")) {
            auto read_pk_f16 = [&](uint32_t k, bool is_hi) -> IrValueId {
                const bool sel_hi = is_hi ? ((op_sel_hi & (1u << k)) != 0u) : ((op_sel & (1u << k)) != 0u);
                const bool neg_k  = is_hi ? ((neg_hi & (1u << k)) != 0u) : ((neg_lo & (1u << k)) != 0u);
                IrValueId u = read_operand_u32(inst.src[k]);
                IrValueId f = emit(sel_hi ? IrOp::UnpackHalfHi : IrOp::UnpackHalfLo, IrType::F32, u);
                if (neg_k) f = emit(IrOp::FNeg, IrType::F32, f);
                return f;
            };
            auto eval_lane = [&](bool is_hi) -> IrValueId {
                IrValueId a = read_pk_f16(0u, is_hi);
                IrValueId b = read_pk_f16(1u, is_hi);
                IrValueId r = a;
                if (mnem_eq(m, "V_PK_FMA_F16")) {
                    r = emit(IrOp::FFma, IrType::F32, a, b, read_pk_f16(2u, is_hi));
                } else if (mnem_eq(m, "V_PK_ADD_F16")) {
                    r = emit(IrOp::FAdd, IrType::F32, a, b);
                } else if (mnem_eq(m, "V_PK_MUL_F16")) {
                    r = emit(IrOp::FMul, IrType::F32, a, b);
                } else if (mnem_eq(m, "V_PK_MIN_F16")) {
                    r = emit(IrOp::FMin, IrType::F32, a, b);
                } else {
                    r = emit(IrOp::FMax, IrType::F32, a, b);
                }
                if (clamp) r = emit(IrOp::FSat, IrType::F32, r);
                return r;
            };
            IrValueId r_lo = eval_lane(false);
            IrValueId r_hi = eval_lane(true);
            write_operand_u32(inst.dst, emit(IrOp::PackHalf2x16, IrType::U32, r_lo, r_hi));
            ++prog_.lifted_inst_count;
            return;
        }

        if (mnem_eq(m, "V_PK_MOV_B32")) {
            IrValueId u0 = read_operand_u32(inst.src[0]);
            IrValueId u1 = read_operand_u32(inst.src[1]);
            IrValueId lo = ((op_sel & 1u) != 0u)
                ? emit(IrOp::LshrU32, IrType::U32, u0, const_u32(16u))
                : emit(IrOp::AndU32, IrType::U32, u0, const_u32(0xFFFFu));
            IrValueId hi_raw = ((op_sel_hi & 2u) != 0u)
                ? emit(IrOp::LshrU32, IrType::U32, u1, const_u32(16u))
                : emit(IrOp::AndU32, IrType::U32, u1, const_u32(0xFFFFu));
            IrValueId hi = emit(IrOp::ShlU32, IrType::U32, hi_raw, const_u32(16u));
            write_operand_u32(inst.dst, emit(IrOp::OrU32, IrType::U32, lo, hi));
            ++prog_.lifted_inst_count;
            return;
        }

        lower_vop3(inst, m);
    }

    void lower_vopc(const Rdna2Instruction& inst, const char* m) {
        const bool is_class = mnem_contains(m, "_CLASS_F32") || mnem_contains(m, "_CLASS_F16");
        const bool is_float = mnem_contains(m, "_F32") || mnem_contains(m, "_F16");
        IrValueId c = kInvalidIrValue;
        if (is_class) {
            const bool is_f16 = mnem_contains(m, "_CLASS_F16");
            const bool is_vop3 = (inst.encoding == Rdna2Encoding::VOP3);
            const bool sdwa_abs0 = inst.is_sdwa && (((inst.extra1 >> 21) & 1u) != 0u);
            const bool sdwa_neg0 = inst.is_sdwa && (((inst.extra1 >> 20) & 1u) != 0u);
            const bool abs0 = inst.src[0].abs || sdwa_abs0 || (is_vop3 && ((inst.extra0 & 1u) != 0u));
            const bool neg0 = inst.src[0].neg || sdwa_neg0 || (is_vop3 && (((inst.extra1 >> 2) & 1u) != 0u));
            const uint32_t sign_mask = is_f16 ? 0x8000u : 0x80000000u;
            const uint32_t abs_mask  = is_f16 ? 0x7FFFu : 0x7FFFFFFFu;

            auto eval_const_class_bit = [&](uint32_t u) -> uint32_t {
                if (is_f16) u &= 0xFFFFu;
                if (abs0) u &= abs_mask;
                if (neg0) u ^= sign_mask;
                const uint32_t sign = is_f16 ? ((u >> 15) & 1u) : ((u >> 31) & 1u);
                const uint32_t exp  = is_f16 ? ((u >> 10) & 0x1Fu) : ((u >> 23) & 0xFFu);
                const uint32_t mant = is_f16 ? (u & 0x3FFu) : (u & 0x7FFFFFu);
                const uint32_t exp_max  = is_f16 ? 0x1Fu : 0xFFu;
                const uint32_t qnan_bit = is_f16 ? 0x200u : 0x400000u;
                if (exp == exp_max) {
                    if (mant == 0u) return sign ? (1u << 2) : (1u << 9); // -Inf / +Inf
                    return (mant & qnan_bit) ? (1u << 1) : (1u << 0);    // QNaN / SNaN
                }
                if (exp == 0u) {
                    if (mant == 0u) return sign ? (1u << 5) : (1u << 6); // -0 / +0
                    return sign ? (1u << 4) : (1u << 7);                 // -Denorm / +Denorm
                }
                return sign ? (1u << 3) : (1u << 8);                     // -Norm / +Norm
            };

            IrValueId cls_bit = kInvalidIrValue;
            const bool src0_is_const = (inst.src[0].kind == Rdna2Operand::Kind::InlineInt ||
                                        inst.src[0].kind == Rdna2Operand::Kind::InlineFloat ||
                                        inst.src[0].kind == Rdna2Operand::Kind::Literal32);
            if (src0_is_const) {
                uint32_t raw_u = inst.src[0].literal;
                if (inst.is_sdwa) {
                    const uint32_t sel = (inst.extra1 >> 16) & 7u;
                    const bool sext = ((inst.extra1 >> 19) & 1u) != 0u;
                    switch (sel) {
                        case 0u: raw_u = raw_u & 0xFFu; if (sext && (raw_u & 0x80u)) raw_u |= 0xFFFFFF00u; break;
                        case 1u: raw_u = (raw_u >> 8) & 0xFFu; if (sext && (raw_u & 0x80u)) raw_u |= 0xFFFFFF00u; break;
                        case 2u: raw_u = (raw_u >> 16) & 0xFFu; if (sext && (raw_u & 0x80u)) raw_u |= 0xFFFFFF00u; break;
                        case 3u: raw_u = (raw_u >> 24) & 0xFFu; if (sext && (raw_u & 0x80u)) raw_u |= 0xFFFFFF00u; break;
                        case 4u: raw_u = raw_u & 0xFFFFu; if (sext && (raw_u & 0x8000u)) raw_u |= 0xFFFF0000u; break;
                        case 5u: raw_u = (raw_u >> 16) & 0xFFFFu; if (sext && (raw_u & 0x8000u)) raw_u |= 0xFFFF0000u; break;
                        default: break;
                    }
                }
                cls_bit = const_u32(eval_const_class_bit(raw_u));
            } else {
                IrValueId u = inst.is_sdwa ? read_sdwa_src_u32(inst, 0u) : read_operand_u32(inst.src[0]);
                if (is_f16) u = emit(IrOp::AndU32, IrType::U32, u, const_u32(0xFFFFu));
                if (abs0)   u = emit(IrOp::AndU32, IrType::U32, u, const_u32(abs_mask));
                if (neg0)   u = emit(IrOp::XorU32, IrType::U32, u, const_u32(sign_mask));
                const uint32_t exp_shift = is_f16 ? 10u : 23u;
                const uint32_t exp_max   = is_f16 ? 0x1Fu : 0xFFu;
                const uint32_t mant_mask = is_f16 ? 0x3FFu : 0x7FFFFFu;
                const uint32_t qnan_bit  = is_f16 ? 0x200u : 0x400000u;
                IrValueId sign = emit(IrOp::LshrU32, IrType::U32, u, const_u32(is_f16 ? 15u : 31u));
                IrValueId exp  = emit(IrOp::AndU32, IrType::U32,
                                      emit(IrOp::LshrU32, IrType::U32, u, const_u32(exp_shift)),
                                      const_u32(exp_max));
                IrValueId mant = emit(IrOp::AndU32, IrType::U32, u, const_u32(mant_mask));
                IrValueId exp_is_max = emit(IrOp::CmpEqU32, IrType::Bool, exp, const_u32(exp_max));
                IrValueId exp_is_z   = emit(IrOp::CmpEqU32, IrType::Bool, exp, const_u32(0u));
                IrValueId mant_is_z  = emit(IrOp::CmpEqU32, IrType::Bool, mant, const_u32(0u));
                IrValueId is_qnan    = emit(IrOp::CmpNeU32, IrType::Bool,
                                            emit(IrOp::AndU32, IrType::U32, mant, const_u32(qnan_bit)),
                                            const_u32(0u));
                IrValueId sign_nz    = emit(IrOp::CmpNeU32, IrType::Bool, sign, const_u32(0u));
                IrValueId inf_bit    = emit(IrOp::SelectU32, IrType::U32, sign_nz, const_u32(1u << 2), const_u32(1u << 9));
                IrValueId nan_bit    = emit(IrOp::SelectU32, IrType::U32, is_qnan, const_u32(1u << 1), const_u32(1u << 0));
                IrValueId max_bit    = emit(IrOp::SelectU32, IrType::U32, mant_is_z, inf_bit, nan_bit);
                IrValueId zero_bit   = emit(IrOp::SelectU32, IrType::U32, sign_nz, const_u32(1u << 5), const_u32(1u << 6));
                IrValueId den_bit    = emit(IrOp::SelectU32, IrType::U32, sign_nz, const_u32(1u << 4), const_u32(1u << 7));
                IrValueId zexp_bit   = emit(IrOp::SelectU32, IrType::U32, mant_is_z, zero_bit, den_bit);
                IrValueId norm_bit   = emit(IrOp::SelectU32, IrType::U32, sign_nz, const_u32(1u << 3), const_u32(1u << 8));
                IrValueId nonmax_bit = emit(IrOp::SelectU32, IrType::U32, exp_is_z, zexp_bit, norm_bit);
                cls_bit = emit(IrOp::SelectU32, IrType::U32, exp_is_max, max_bit, nonmax_bit);
            }
            IrValueId mask_u = inst.is_sdwa ? read_sdwa_src_u32(inst, 1u) : read_operand_u32(inst.src[1]);
            IrValueId hit = emit(IrOp::AndU32, IrType::U32, mask_u, cls_bit);
            c = emit(IrOp::CmpNeU32, IrType::Bool, hit, const_u32(0u));
        } else if (is_float) {
            IrValueId a = inst.is_sdwa ? read_sdwa_src_f32(inst, 0u) : read_operand_f32(inst.src[0]);
            IrValueId b = inst.is_sdwa ? read_sdwa_src_f32(inst, 1u) : read_operand_f32(inst.src[1]);
            IrOp op = IrOp::FCmpEq;
            if (mnem_contains(m, "_LT_"))      op = IrOp::FCmpLt;
            else if (mnem_contains(m, "_LE_")) op = IrOp::FCmpLe;
            else if (mnem_contains(m, "_GT_")) op = IrOp::FCmpGt;
            else if (mnem_contains(m, "_GE_")) op = IrOp::FCmpGe;
            else if (mnem_contains(m, "_NEQ_") || mnem_contains(m, "_LG_") || mnem_contains(m, "_NE_")) op = IrOp::FCmpNe;
            else if (mnem_contains(m, "_O_"))  op = IrOp::FCmpOrd;
            else if (mnem_contains(m, "_U_"))  op = IrOp::FCmpUno;
            c = emit(op, IrType::Bool, a, b);
        } else {
            IrValueId a = inst.is_sdwa ? read_sdwa_src_u32(inst, 0u) : read_operand_u32(inst.src[0]);
            IrValueId b = inst.is_sdwa ? read_sdwa_src_u32(inst, 1u) : read_operand_u32(inst.src[1]);
            const bool is_signed = mnem_contains(m, "_I32");
            IrOp op = IrOp::CmpEqU32;
            if (mnem_contains(m, "_LT_"))      op = is_signed ? IrOp::CmpLtI32 : IrOp::CmpLtU32;
            else if (mnem_contains(m, "_LE_")) op = is_signed ? IrOp::CmpLeI32 : IrOp::CmpLeU32;
            else if (mnem_contains(m, "_GT_")) op = is_signed ? IrOp::CmpGtI32 : IrOp::CmpGtU32;
            else if (mnem_contains(m, "_GE_")) op = is_signed ? IrOp::CmpGeI32 : IrOp::CmpGeU32;
            else if (mnem_contains(m, "_NE_") || mnem_contains(m, "_LG_")) op = IrOp::CmpNeU32;
            c = emit(op, IrType::Bool, a, b);
        }
        IrValueId mask = emit(IrOp::SelectU32, IrType::U32, c, const_u32(1u), const_u32(0u));
        const bool is_cmpx = mnem_starts(m, "V_CMPX_");
        if (is_cmpx) {
            IrValueId cur_exec = read_reg(IrRegFile::EXEC, 0);
            IrValueId cur_b = emit(IrOp::SelectU32, IrType::U32,
                                   emit(IrOp::CmpNeU32, IrType::Bool, cur_exec, const_u32(0u)),
                                   const_u32(1u), const_u32(0u));
            IrValueId new_exec = emit(IrOp::AndU32, IrType::U32, cur_b, mask);
            write_reg(IrRegFile::EXEC, 0, new_exec);
            if (inst.dst.kind == Rdna2Operand::Kind::SGPR) {
                write_operand_u32(inst.dst, new_exec);
            }
        } else if (inst.dst.kind == Rdna2Operand::Kind::SGPR) {
            write_operand_u32(inst.dst, mask);
        } else {
            write_reg(IrRegFile::VCC, 0, mask);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_vintrp(const Rdna2Instruction& inst) {
        const uint32_t attr = inst.extra0;
        const uint32_t chan = inst.extra1;
        IrValueId r = kInvalidIrValue;
        if (inst.opcode == 0u) { // P1
            r = emit(IrOp::InterpP1, IrType::F32, read_operand_f32(inst.src[0]),
                     kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, attr, chan);
        } else if (inst.opcode == 1u) { // P2
            r = emit(IrOp::InterpP2, IrType::F32, read_operand_f32(inst.dst), read_operand_f32(inst.src[0]),
                     kInvalidIrValue, kInvalidIrValue, attr, chan);
        } else { // MOV
            r = emit(IrOp::InterpMov, IrType::F32,
                     kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, attr, chan);
        }
        write_operand_f32(inst.dst, r);
        ++prog_.lifted_inst_count;
    }

    void lower_smem(const Rdna2Instruction& inst, const char* m) {
        uint32_t dwords = 1u;
        if (mnem_contains(m, "X16"))     dwords = 16u;
        else if (mnem_contains(m, "X8")) dwords = 8u;
        else if (mnem_contains(m, "X4")) dwords = 4u;
        else if (mnem_contains(m, "X2")) dwords = 2u;
        const uint32_t sbase = inst.src[0].reg;
        const uint32_t sdst  = inst.dst.reg;
        IrValueId soff = (inst.src_count >= 2) ? read_operand_u32(inst.src[1]) : const_u32(0u);
        prog_.uses_bindless_mem = true;
        emit(IrOp::SmemLoad, IrType::Void, soff,
             kInvalidIrValue, kInvalidIrValue, kInvalidIrValue,
             sbase, inst.extra0, dwords, sdst);
        ++prog_.lifted_inst_count;
    }

    void lower_mubuf(const Rdna2Instruction& inst, const char* m) {
        prog_.uses_bindless_mem = true;
        const uint32_t srsrc = inst.src[1].reg;
        const uint32_t vreg  = inst.dst.reg;
        const bool is_store  = mnem_contains(m, "STORE");
        const bool is_atomic = mnem_contains(m, "ATOMIC");

        uint32_t comps = 1u;
        if (mnem_contains(m, "X4") || mnem_contains(m, "XYZW"))      comps = 4u;
        else if (mnem_contains(m, "X3") || mnem_contains(m, "XYZ"))  comps = 3u;
        else if (mnem_contains(m, "X2") || mnem_contains(m, "XY"))   comps = 2u;

        // GFX10 MUBUF/MTBUF extra1: bit0 = OFFEN, bit1 = IDXEN
        const bool offen = (inst.extra1 & 1u) != 0u;
        const bool idxen = (inst.extra1 & 2u) != 0u;
        IrValueId soff = (inst.src_count >= 3) ? read_operand_u32(inst.src[2]) : const_u32(0u);
        IrValueId addr = const_u32(0u);
        IrValueId extra_off = kInvalidIrValue;
        if (idxen) {
            addr = read_operand_u32(inst.src[0]); // vertex/element index
            if (offen) {
                IrValueId voff = read_reg(IrRegFile::VGPR, inst.src[0].reg + 1u);
                extra_off = emit(IrOp::AddU32, IrType::U32, voff, soff);
            } else {
                extra_off = soff;
            }
        } else if (offen) {
            IrValueId vaddr = read_operand_u32(inst.src[0]);
            addr = emit(IrOp::AddU32, IrType::U32, vaddr, soff);
        } else {
            addr = soff;
        }
        const uint32_t comps_packed = comps | (idxen ? 0x100u : 0u);

        if (is_atomic) {
            IrValueId val = read_reg(IrRegFile::VGPR, vreg);
            uint32_t kind = 0u; // 0=Add, 1=Min, 2=Max, 3=And, 4=Or, 5=Xor, 6=Exchange
            if (mnem_contains(m, "MIN")) kind = 1u;
            else if (mnem_contains(m, "MAX")) kind = 2u;
            else if (mnem_contains(m, "AND")) kind = 3u;
            else if (mnem_contains(m, "OR"))  kind = 4u;
            else if (mnem_contains(m, "XOR")) kind = 5u;
            else if (mnem_contains(m, "SWAP")) kind = 6u;
            emit(IrOp::BufferAtomic, IrType::Void, addr, val,
                 kInvalidIrValue, kInvalidIrValue, srsrc, kind, inst.extra0, vreg);
        } else if (is_store) {
            IrValueId d0 = read_reg(IrRegFile::VGPR, vreg);
            IrValueId d1 = (comps >= 2u) ? read_reg(IrRegFile::VGPR, vreg + 1u) : kInvalidIrValue;
            IrValueId d2 = (comps >= 3u) ? read_reg(IrRegFile::VGPR, vreg + 2u) : kInvalidIrValue;
            emit(IrOp::BufferStore, IrType::Void, addr, d0, d1, d2, srsrc, inst.extra0, comps_packed, vreg);
        } else if (inst.encoding == Rdna2Encoding::MTBUF) {
            const uint32_t gfx10_fmt = (inst.extra1 >> 8) & 0x7Fu;
            const bool is_d16 = mnem_contains(m, "_D16_");
            const uint32_t fmt_packed = comps | (idxen ? 0x100u : 0u) | (is_d16 ? 0x200u : 0u) | (gfx10_fmt << 16u);
            emit(IrOp::TBufferLoadFmt, IrType::Void, addr,
                 extra_off, kInvalidIrValue, kInvalidIrValue, srsrc, inst.extra0, fmt_packed, vreg);
        } else {
            emit(IrOp::BufferLoad, IrType::Void, addr,
                 extra_off, kInvalidIrValue, kInvalidIrValue, srsrc, inst.extra0, comps_packed, vreg);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_mimg(const Rdna2Instruction& inst, const char* m) {
        prog_.uses_bindless_mem = true;
        prog_.uses_images = true;
        const uint32_t srsrc = inst.src[1].reg;
        const uint32_t ssamp = inst.src[2].reg;
        const uint32_t vaddr = inst.src[0].reg;
        const uint32_t vdata = inst.dst.reg;
        const uint32_t dmask = inst.extra0 ? inst.extra0 : 0xFu;
        const uint32_t mimg_dim = inst.extra1 & 0x7u;
        const bool is_d16 = (inst.extra1 & (1u << 9u)) != 0u;
        const uint32_t dmask_packed = dmask | (is_d16 ? 0x100u : 0u) | (mimg_dim << 12u);

        const uint32_t vaddr1 = (inst.src_count >= 4 && inst.src[3].kind == Rdna2Operand::Kind::VGPR)
            ? inst.src[3].reg : (vaddr + 1u);
        const bool has_nsa2 = (inst.extra1 & (1u << 24u)) != 0u;
        const uint32_t vaddr2 = has_nsa2 ? ((inst.extra1 >> 16u) & 0xFFu) : (vaddr + 2u);

        IrValueId c0 = read_reg(IrRegFile::VGPR, vaddr);
        IrValueId c1 = const_u32(0u);
        IrValueId c2 = const_u32(0u);
        if (mimg_dim == 0u) {
            if (mnem_contains(m, "LOAD")) {
                c1 = const_u32(0u);
                c2 = mnem_contains(m, "_MIP") ? read_reg(IrRegFile::VGPR, vaddr1) : const_u32(0u);
            } else if (!mnem_contains(m, "STORE")) {
                c1 = const_u32(0x3F000000u); // 0.5f
                c2 = (mnem_contains(m, "_L") && !mnem_contains(m, "_LZ")) ? read_reg(IrRegFile::VGPR, vaddr1) : const_u32(0u);
            }
        } else {
            c1 = read_reg(IrRegFile::VGPR, vaddr1);
            c2 = (mimg_dim == 2u || mimg_dim == 5u || mimg_dim == 3u)
                ? read_reg(IrRegFile::VGPR, vaddr2)
                : const_u32(0u);
        }

        if (mnem_contains(m, "STORE")) {
            IrValueId d0 = read_reg(IrRegFile::VGPR, vdata);
            IrValueId d1 = read_reg(IrRegFile::VGPR, vdata + 1u);
            emit(IrOp::ImageStore, IrType::Void, c0, c1, d0, d1, srsrc, dmask, vdata, 0u);
        } else if (mnem_contains(m, "LOAD")) {
            emit(IrOp::ImageLoad, IrType::Void, c0, c1, c2,
                 kInvalidIrValue, srsrc, dmask_packed, vdata, 0u);
        } else {
            emit(IrOp::ImageSample, IrType::Void, c0, c1, c2,
                 kInvalidIrValue, srsrc, ssamp, dmask_packed, vdata);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_lds(const Rdna2Instruction& inst, const char* m) {
        prog_.uses_lds = true;
        IrValueId addr = read_operand_u32(inst.src[0]);
        const uint32_t off0 = inst.extra0;
        if (mnem_contains(m, "WRITE")) {
            const uint32_t comps = mnem_contains(m, "B64") || mnem_contains(m, "2ST") ? 2u : 1u;
            IrValueId d0 = read_operand_u32(inst.src[1]);
            IrValueId d1 = (comps >= 2u) ? read_operand_u32(inst.src[2]) : kInvalidIrValue;
            emit(IrOp::LdsStore, IrType::Void, addr, d0, d1, kInvalidIrValue, off0, comps, 0u, 0u);
        } else if (mnem_contains(m, "ADD") || mnem_contains(m, "MIN") || mnem_contains(m, "MAX") ||
                   mnem_contains(m, "AND") || mnem_contains(m, "OR")  || mnem_contains(m, "XOR") ||
                   mnem_contains(m, "WRXCHG")) {
            IrValueId d0 = read_operand_u32(inst.src[1]);
            uint32_t kind = 0u;
            if (mnem_contains(m, "MIN")) kind = 1u;
            else if (mnem_contains(m, "MAX")) kind = 2u;
            else if (mnem_contains(m, "AND")) kind = 3u;
            else if (mnem_contains(m, "OR"))  kind = 4u;
            else if (mnem_contains(m, "XOR")) kind = 5u;
            else if (mnem_contains(m, "WRXCHG")) kind = 6u;
            emit(IrOp::LdsAtomic, IrType::Void, addr, d0, kInvalidIrValue, kInvalidIrValue,
                 off0, kind, inst.dst.reg, 0u);
        } else {
            const uint32_t comps = mnem_contains(m, "B64") || mnem_contains(m, "2ST") ? 2u : 1u;
            emit(IrOp::LdsLoad, IrType::Void, addr, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue,
                 off0, comps, inst.dst.reg, 0u);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_flat(const Rdna2Instruction& inst, const char* m) {
        prog_.uses_bindless_mem = true;
        IrValueId vaddr = read_operand_u32(inst.src[0]);
        const uint32_t saddr = inst.src[2].reg;
        const uint32_t vreg  = inst.dst.reg;
        uint32_t comps = 1u;
        if (mnem_contains(m, "X4"))      comps = 4u;
        else if (mnem_contains(m, "X3")) comps = 3u;
        else if (mnem_contains(m, "X2")) comps = 2u;

        if (mnem_contains(m, "STORE")) {
            IrValueId d0 = read_operand_u32(inst.src[1]);
            emit(IrOp::BufferStore, IrType::Void, vaddr, d0, kInvalidIrValue, kInvalidIrValue,
                 saddr, inst.extra0, comps, inst.src[1].reg);
        } else {
            emit(IrOp::BufferLoad, IrType::Void, vaddr, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue,
                 saddr, inst.extra0, comps, vreg);
        }
        ++prog_.lifted_inst_count;
    }

    void lower_exp(const Rdna2Instruction& inst) {
        const uint32_t target = inst.opcode;
        const uint32_t compr  = inst.extra1 & 1u;

        if (target == 20u) { // EXP_PRIM (RDNA2 NGG/Mesh primitive indices in vsrc0)
            IrValueId prim_bits = read_operand_u32(inst.src[0]);
            emit(IrOp::ExportPrim, IrType::Void, prim_bits);
            ++prog_.lifted_inst_count;
            return;
        }

        IrValueId c0 = read_operand_f32(inst.src[0]);
        IrValueId c1 = read_operand_f32(inst.src[1]);
        IrValueId c2 = read_operand_f32(inst.src[2]);
        IrValueId c3 = read_operand_f32(inst.src[3]);

        if (target == 12u) {
            emit(IrOp::ExportPos0, IrType::Void, c0, c1, c2, c3);
        } else if (target == 8u) {
            emit(IrOp::ExportDepth, IrType::Void, c0);
        } else if (target <= 7u) {
            emit(IrOp::ExportMrt, IrType::Void, c0, c1, c2, c3, target, compr);
        } else if (target >= 32u && target < 48u) {
            emit(IrOp::ExportParam, IrType::Void, c0, c1, c2, c3, target - 32u);
        }
        ++prog_.lifted_inst_count;
    }

    IrProgram&                                 prog_;
    std::unordered_map<std::string, uint64_t>* audit_fallbacks_ = nullptr;
    IrBlock*                                   cur_             = nullptr;
    bool try_lookup_spill_sgpr(const Rdna2Operand& vop, const Rdna2Operand& lane_op, uint32_t& out_sgpr) const {
        if (!spill_sgpr_map_ || vop.kind != Rdna2Operand::Kind::VGPR || vop.reg >= 256u) return false;
        if (lane_op.kind != Rdna2Operand::Kind::InlineInt && lane_op.kind != Rdna2Operand::Kind::Literal32) return false;
        if (lane_op.literal >= 64u) return false;
        const uint32_t key = (vop.reg << 6u) | (lane_op.literal & 0x3Fu);
        auto it = spill_sgpr_map_->find(key);
        if (it == spill_sgpr_map_->end()) return false;
        out_sgpr = it->second;
        return true;
    }

    const std::unordered_map<uint32_t, uint32_t>* spill_sgpr_map_ = nullptr;
    IrValueId                                     next_id_        = 0;
};

} // namespace

bool build_rdna2_ir(const Rdna2DecodedProgram& prog,
                    const Rdna2Cfg& cfg,
                    IrProgram& out,
                    std::unordered_map<std::string, uint64_t>* audit_fallbacks) {
    out = IrProgram{};
    if (cfg.blocks.empty()) {
        return false;
    }

    out.stage             = prog.stage;
    out.num_sgprs         = std::clamp(cfg.max_sgpr_used + 8u, 32u, 112u);
    out.num_vgprs         = std::clamp(cfg.max_vgpr_used + 8u, 16u, 256u);
    out.vinterp_attr_mask = cfg.vinterp_attr_mask;
    out.param_export_mask = cfg.param_export_mask;
    out.mrt_export_mask   = cfg.mrt_export_mask;
    out.exports_pos0      = cfg.exports_pos0;
    out.exports_prim      = cfg.exports_prim;
    out.exports_depth     = cfg.exports_depth;
    out.has_gs_alloc_req  = cfg.has_gs_alloc_req;
    out.uses_lds          = cfg.uses_lds;
    out.uses_wave64       = cfg.uses_wave64;
    out.uses_discard      = cfg.uses_discard;
    out.is_mega_shader    = cfg.is_mega_shader;

    // Default compute threadgroup shape (Wave64/Wave32 compatible 64x1x1).
    out.cs_threads_x = 64u;
    out.cs_threads_y = 1u;
    out.cs_threads_z = 1u;

    // Detect 2-wave (128-thread) RDNA2 NGG/Mesh shaders (reading s3[27:24] wave_id or V_MBCNT_HI)
    if (prog.stage == ShaderStage::Mesh) {
        bool uses_two_waves = false;
        for (const auto& inst : prog.instructions) {
            const char* m = inst.mnemonic ? inst.mnemonic : "";
            if (mnem_eq(m, "V_MBCNT_HI_U32_B32")) {
                uses_two_waves = true;
                break;
            }
            if ((mnem_starts(m, "S_BFE_U32") || mnem_starts(m, "S_AND_B32") || mnem_starts(m, "S_LSHR_B32")) &&
                inst.src[0].kind == Rdna2Operand::Kind::SGPR && inst.src[0].reg == 3u) {
                if (inst.src[1].kind == Rdna2Operand::Kind::Literal32 &&
                    (inst.src[1].literal == 0x00040018u || inst.src[1].literal == 0x0F000000u ||
                     inst.src[1].literal == 0x00030018u || inst.src[1].literal == 0x07000000u)) {
                    uses_two_waves = true;
                    break;
                }
                if (inst.src[1].kind == Rdna2Operand::Kind::InlineInt && inst.src[1].literal == 24u) {
                    uses_two_waves = true;
                    break;
                }
            }
        }
        if (uses_two_waves) {
            out.ms_threads_x = 128u;
            out.ms_max_verts = 128u;
            out.ms_max_prims = 128u;
        }
    }

    // Detect Pixel Shaders that read v[2] as packed POS_FIXED_PT ((y<<16)|x) via integer/SDWA ops
    // after using v[0..1] for V_INTERP (e.g. blue-noise dithering ps=0x8A9328353D388E99).
    if (prog.stage == ShaderStage::Pixel && out.vinterp_attr_mask != 0u) {
        for (const auto& inst : prog.instructions) {
            // Stop if v[2] is written before being read
            if (inst.dst.kind == Rdna2Operand::Kind::VGPR && inst.dst.reg == 2u &&
                inst.encoding != Rdna2Encoding::VINTRP) {
                break;
            }
            bool reads_v2 = false;
            for (uint8_t k = 0; k < inst.src_count; ++k) {
                if (inst.src[k].kind == Rdna2Operand::Kind::VGPR && inst.src[k].reg == 2u) {
                    reads_v2 = true;
                    break;
                }
            }
            if (!reads_v2) continue;
            const char* m = inst.mnemonic ? inst.mnemonic : "";
            const bool is_int_or_sdwa_word = inst.is_sdwa ||
                mnem_contains(m, "_B32") || mnem_contains(m, "_U32") || mnem_contains(m, "_I32");
            const bool is_float_op = mnem_contains(m, "_F32") && !mnem_contains(m, "_U32") && !mnem_contains(m, "_I32");
            if (is_int_or_sdwa_word && !is_float_op) {
                out.ps_v2_pos_fixed_pt = true;
            }
            break;
        }
    }

    // Pre-scan for LLVM AMDGPU SGPR-to-VGPR spill slots (V_WRITELANE_B32 / V_READLANE_B32).
    // On Wave32 hardware (RTX), modulo-32 lane folding causes lanes 32..63 to overwrite lanes 0..31
    // and corrupts per-thread VCC/EXEC spills. Remap pure spill VGPRs (never touched by non-spill
    // vector ops and accessed with constant lane 0..63) to dedicated virtual per-thread SGPRs.
    bool has_writelane[256]{};
    bool has_non_spill_use[256]{};
    for (uint32_t v = 0u; v < 6u; ++v) {
        has_non_spill_use[v] = true; // Preserve stage ABI input VGPRs v[0..5]
    }
    for (const auto& attr : prog.fetch_attrs) {
        for (uint32_t c = 0u; c < std::max<uint32_t>(attr.comp_count, 1u); ++c) {
            if (attr.dst_vgpr + c < 256u) has_non_spill_use[attr.dst_vgpr + c] = true;
        }
    }
    auto mark_vgpr_span = [&](uint32_t base, uint32_t count) {
        for (uint32_t c = 0u; c < count && (base + c) < 256u; ++c) {
            has_non_spill_use[base + c] = true;
        }
    };
    auto is_const_lane64 = [](const Rdna2Operand& op) -> bool {
        return (op.kind == Rdna2Operand::Kind::InlineInt || op.kind == Rdna2Operand::Kind::Literal32) &&
               op.literal < 64u;
    };
    for (const auto& inst : prog.instructions) {
        const char* m = inst.mnemonic ? inst.mnemonic : "";
        const bool is_wl = (inst.encoding == Rdna2Encoding::VOP3 && mnem_eq(m, "V_WRITELANE_B32"));
        const bool is_rl = (inst.encoding == Rdna2Encoding::VOP3 && mnem_eq(m, "V_READLANE_B32"));
        if (is_wl) {
            if (inst.dst.kind == Rdna2Operand::Kind::VGPR && inst.dst.reg < 256u) {
                if (is_const_lane64(inst.src[1])) {
                    has_writelane[inst.dst.reg] = true;
                } else {
                    has_non_spill_use[inst.dst.reg] = true;
                }
            }
            if (inst.src[0].kind == Rdna2Operand::Kind::VGPR && inst.src[0].reg < 256u) {
                has_non_spill_use[inst.src[0].reg] = true;
            }
            if (inst.src[1].kind == Rdna2Operand::Kind::VGPR && inst.src[1].reg < 256u) {
                has_non_spill_use[inst.src[1].reg] = true;
            }
            continue;
        }
        if (is_rl) {
            if (inst.src[0].kind == Rdna2Operand::Kind::VGPR && inst.src[0].reg < 256u) {
                if (!is_const_lane64(inst.src[1])) {
                    has_non_spill_use[inst.src[0].reg] = true;
                }
            }
            if (inst.src[1].kind == Rdna2Operand::Kind::VGPR && inst.src[1].reg < 256u) {
                has_non_spill_use[inst.src[1].reg] = true;
            }
            if (inst.dst.kind == Rdna2Operand::Kind::VGPR && inst.dst.reg < 256u) {
                has_non_spill_use[inst.dst.reg] = true;
            }
            continue;
        }
        auto mem_data_span = [&](const Rdna2Instruction& mi, const char* mm) -> uint32_t {
            if (mi.encoding == Rdna2Encoding::MIMG) {
                if (mnem_contains(mm, "GATHER4")) return 4u;
                uint32_t dm = mi.extra0 & 0xFu;
                uint32_t cnt = 0u;
                while (dm) { cnt += (dm & 1u); dm >>= 1u; }
                return std::max<uint32_t>(cnt, 1u);
            }
            if (mnem_contains(mm, "X4") || mnem_contains(mm, "XYZW") || mnem_contains(mm, "B128")) return 4u;
            if (mnem_contains(mm, "X3") || mnem_contains(mm, "XYZ")  || mnem_contains(mm, "B96"))  return 3u;
            if (mnem_contains(mm, "X2") || mnem_contains(mm, "_XY")  || mnem_contains(mm, "B64") ||
                mnem_contains(mm, "U64") || mnem_contains(mm, "2ST") || mnem_contains(mm, "2_B32")) return 2u;
            return 1u;
        };
        uint32_t dst_span = 1u;
        uint32_t src0_span = 1u;
        uint32_t src1_span = 1u;
        if (inst.encoding == Rdna2Encoding::MUBUF || inst.encoding == Rdna2Encoding::MTBUF) {
            dst_span = mem_data_span(inst, m);
            const bool offen = (inst.extra1 & 1u) != 0u;
            const bool idxen = (inst.extra1 & 2u) != 0u;
            src0_span = (offen && idxen) ? 2u : ((offen || idxen) ? 1u : 0u);
        } else if (inst.encoding == Rdna2Encoding::MIMG) {
            dst_span = mem_data_span(inst, m);
            if (inst.dword_count > 2u) {
                src0_span = 1u; // NSA encodes extra coord VGPRs explicitly in raw_words[2..]
            } else {
                const uint32_t dim = inst.extra1 & 0x7u;
                src0_span = (dim == 0u) ? 1u : ((dim == 1u) ? 2u : 3u);
                if (mnem_contains(m, "_L") || mnem_contains(m, "_B") || mnem_contains(m, "_MIP") || mnem_contains(m, "_C")) {
                    src0_span = std::min<uint32_t>(src0_span + 1u, 4u);
                }
            }
        } else if (inst.encoding == Rdna2Encoding::FLAT) {
            dst_span = mem_data_span(inst, m);
            src1_span = dst_span;
            const bool has_saddr = (inst.src_count > 2u && inst.src[2].kind == Rdna2Operand::Kind::SGPR);
            src0_span = has_saddr ? 1u : 2u;
        } else if (inst.encoding == Rdna2Encoding::LDS) {
            dst_span = mem_data_span(inst, m);
            src1_span = dst_span;
            src0_span = 1u;
        }
        if (inst.dst.kind == Rdna2Operand::Kind::VGPR && inst.dst.reg < 256u) {
            mark_vgpr_span(inst.dst.reg, dst_span);
        }
        for (uint8_t k = 0u; k < inst.src_count; ++k) {
            if (inst.src[k].kind == Rdna2Operand::Kind::VGPR && inst.src[k].reg < 256u) {
                const uint32_t sp = (k == 0u) ? src0_span : ((k == 1u) ? src1_span : 1u);
                mark_vgpr_span(inst.src[k].reg, sp);
            }
        }
        if (inst.encoding == Rdna2Encoding::MIMG && inst.dword_count > 2u) {
            for (uint32_t w = 2u; w < inst.dword_count && w < 5u; ++w) {
                for (uint32_t b = 0u; b < 4u; ++b) {
                    has_non_spill_use[(inst.raw_words[w] >> (b * 8u)) & 0xFFu] = true;
                }
            }
        }
    }
    std::unordered_map<uint32_t, uint32_t> spill_sgpr_map;
    for (const auto& inst : prog.instructions) {
        if (inst.encoding != Rdna2Encoding::VOP3) continue;
        const char* m = inst.mnemonic ? inst.mnemonic : "";
        uint32_t vreg = 256u;
        if (mnem_eq(m, "V_WRITELANE_B32") && inst.dst.kind == Rdna2Operand::Kind::VGPR) {
            vreg = inst.dst.reg;
        } else if (mnem_eq(m, "V_READLANE_B32") && inst.src[0].kind == Rdna2Operand::Kind::VGPR) {
            vreg = inst.src[0].reg;
        }
        if (vreg >= 256u || !has_writelane[vreg] || has_non_spill_use[vreg]) continue;
        if (!is_const_lane64(inst.src[1])) continue;
        const uint32_t key = (vreg << 6u) | (inst.src[1].literal & 0x3Fu);
        if (spill_sgpr_map.find(key) == spill_sgpr_map.end()) {
            spill_sgpr_map.emplace(key, out.num_sgprs++);
        }
    }

    IrBuilder builder(out, spill_sgpr_map.empty() ? nullptr : &spill_sgpr_map, audit_fallbacks);
    out.blocks.reserve(cfg.blocks.size());

    for (const auto& cb : cfg.blocks) {
        builder.begin_block(cb);
        for (uint32_t i = cb.start_inst; i < cb.end_inst; ++i) {
            builder.lower_instruction(prog.instructions[i]);
        }
    }
    return true;
}

} // namespace mendoza::shader

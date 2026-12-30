// ============================================================================
//  Mendoza | GTA VI — AMD RDNA2 (GFX10) Minimal UI Instruction Decoder
// ============================================================================

#include "rdna2_decoder.h"

#include <spdlog/fmt/fmt.h>

#include <cstring>
#include <sstream>

namespace mendoza::gpu::rdna2 {

namespace {

uint32_t read_u32(const uint8_t* p) {
    uint32_t v = 0;
    std::memcpy(&v, p, 4);
    return v;
}

Rdna2Operand decode_scalar_or_vgpr_9bit(uint32_t enc, uint32_t lit_word, uint32_t& max_sgpr, uint32_t& max_vgpr) {
    Rdna2Operand op{};
    if (enc <= 105u) {
        op.kind = Rdna2Operand::Kind::SGPR;
        op.reg  = enc;
        if (enc > max_sgpr) max_sgpr = enc;
    } else if (enc >= 256u && enc <= 511u) {
        op.kind = Rdna2Operand::Kind::VGPR;
        op.reg  = enc - 256u;
        if (op.reg > max_vgpr) max_vgpr = op.reg;
    } else if (enc >= 128u && enc <= 192u) {
        op.kind    = Rdna2Operand::Kind::InlineInt;
        op.literal = enc - 128u;
    } else if (enc >= 193u && enc <= 208u) {
        op.kind    = Rdna2Operand::Kind::InlineInt;
        op.literal = static_cast<uint32_t>(-static_cast<int32_t>(enc - 192u));
    } else if (enc >= 240u && enc <= 248u) {
        op.kind = Rdna2Operand::Kind::InlineFloat;
        op.reg  = enc;
        static constexpr uint32_t kInlineFloatBits[9] = {
            0x3F000000u, // 240: +0.5f
            0xBF000000u, // 241: -0.5f
            0x3F800000u, // 242: +1.0f
            0xBF800000u, // 243: -1.0f
            0x40000000u, // 244: +2.0f
            0xC0000000u, // 245: -2.0f
            0x40800000u, // 246: +4.0f
            0xC0800000u, // 247: -4.0f
            0x3E22F983u, // 248: 1.0f / (2.0f * PI)
        };
        op.literal = kInlineFloatBits[enc - 240u];
    } else if (enc == 255u) {
        op.kind    = Rdna2Operand::Kind::Literal32;
        op.literal = lit_word;
    } else {
        op.kind = Rdna2Operand::Kind::Special;
        op.reg  = enc;
    }
    return op;
}

Rdna2Operand make_vgpr(uint32_t vreg, uint32_t& max_vgpr) {
    Rdna2Operand op{};
    op.kind = Rdna2Operand::Kind::VGPR;
    op.reg  = vreg;
    if (vreg > max_vgpr) max_vgpr = vreg;
    return op;
}

Rdna2Operand make_sgpr(uint32_t sreg, uint32_t& max_sgpr) {
    Rdna2Operand op{};
    if (sreg <= 105u) {
        op.kind = Rdna2Operand::Kind::SGPR;
        op.reg  = sreg;
        if (sreg > max_sgpr) max_sgpr = sreg;
    } else {
        op.kind = Rdna2Operand::Kind::Special;
        op.reg  = sreg;
    }
    return op;
}

const char* lookup_sopp(uint32_t op) {
    // Pure GFX10 / RDNA2 SOPP table (LLVM SOPInstructions.td)
    switch (op) {
        case 0:  return "S_NOP";
        case 1:  return "S_ENDPGM";
        case 2:  return "S_BRANCH";
        case 3:  return "S_WAKEUP";
        case 4:  return "S_CBRANCH_SCC0";
        case 5:  return "S_CBRANCH_SCC1";
        case 6:  return "S_CBRANCH_VCCZ";
        case 7:  return "S_CBRANCH_VCCNZ";
        case 8:  return "S_CBRANCH_EXECZ";
        case 9:  return "S_CBRANCH_EXECNZ";
        case 10: return "S_BARRIER";
        case 11: return "S_SETKILL";
        case 12: return "S_WAITCNT";
        case 13: return "S_SETHALT";
        case 14: return "S_SLEEP";
        case 15: return "S_SETPRIO";
        case 16: return "S_SENDMSG";
        case 17: return "S_SENDMSGHALT";
        case 18: return "S_TRAP";
        case 19: return "S_ICACHE_INV";
        case 20: return "S_INCPERFLEVEL";
        case 21: return "S_DECPERFLEVEL";
        case 22: return "S_TTRACEDATA";
        case 27: return "S_ENDPGM_SAVED";
        case 30: return "S_ENDPGM_ORDERED_PS_DONE";
        case 31: return "S_CODE_END";
        case 32: return "S_INST_PREFETCH";
        case 33: return "S_CLAUSE";
        case 34: return "S_WAIT_IDLE";
        case 35: return "S_WAITCNT_DEPCTR";
        case 36: return "S_ROUND_MODE";
        case 37: return "S_DENORM_MODE";
        case 38: return "S_TTRACEDATA_IMM";
        default: return nullptr;
    }
}

const char* lookup_sop1(uint32_t op) {
    // Pure GFX10 / RDNA2 SOP1 table
    switch (op) {
        case 3:  return "S_MOV_B32";
        case 4:  return "S_MOV_B64";
        case 5:  return "S_CMOV_B32";
        case 6:  return "S_CMOV_B64";
        case 7:  return "S_NOT_B32";
        case 8:  return "S_NOT_B64";
        case 9:  return "S_WQM_B32";
        case 10: return "S_WQM_B64";
        case 11: return "S_BREV_B32";
        case 12: return "S_BREV_B64";
        case 13: return "S_BCNT0_I32_B32";
        case 14: return "S_BCNT0_I32_B64";
        case 15: return "S_BCNT1_I32_B32";
        case 16: return "S_BCNT1_I32_B64";
        case 17: return "S_FF0_I32_B32";
        case 18: return "S_FF0_I32_B64";
        case 19: return "S_FF1_I32_B32";
        case 20: return "S_FF1_I32_B64";
        case 21: return "S_FLBIT_I32_B32";
        case 22: return "S_FLBIT_I32_B64";
        case 23: return "S_FLBIT_I32";
        case 24: return "S_FLBIT_I32_I64";
        case 25: return "S_SEXT_I32_I8";
        case 26: return "S_SEXT_I32_I16";
        case 27: return "S_BITSET0_B32";
        case 28: return "S_BITSET0_B64";
        case 29: return "S_BITSET1_B32";
        case 30: return "S_BITSET1_B64";
        case 31: return "S_GETPC_B64";
        case 32: return "S_SETPC_B64";
        case 33: return "S_SWAPPC_B64";
        case 34: return "S_RFE_B64";
        case 36: return "S_AND_SAVEEXEC_B64";
        case 37: return "S_OR_SAVEEXEC_B64";
        case 38: return "S_XOR_SAVEEXEC_B64";
        case 39: return "S_ANDN2_SAVEEXEC_B64";
        case 40: return "S_ORN2_SAVEEXEC_B64";
        case 41: return "S_NAND_SAVEEXEC_B64";
        case 42: return "S_NOR_SAVEEXEC_B64";
        case 43: return "S_XNOR_SAVEEXEC_B64";
        case 44: return "S_QUADMASK_B32";
        case 45: return "S_QUADMASK_B64";
        case 46: return "S_MOVRELS_B32";
        case 47: return "S_MOVRELS_B64";
        case 48: return "S_MOVRELD_B32";
        case 49: return "S_MOVRELD_B64";
        case 52: return "S_ABS_I32";
        case 53: return "S_MOV_FED_B32";
        case 55: return "S_ANDN1_SAVEEXEC_B64";
        case 56: return "S_ORN1_SAVEEXEC_B64";
        case 57: return "S_ANDN1_WREXEC_B64";
        case 58: return "S_ANDN2_WREXEC_B64";
        case 59: return "S_BITREPLICATE_B64_B32";
        case 60: return "S_AND_SAVEEXEC_B32";
        case 61: return "S_OR_SAVEEXEC_B32";
        case 62: return "S_XOR_SAVEEXEC_B32";
        case 63: return "S_ANDN2_SAVEEXEC_B32";
        case 64: return "S_ORN2_SAVEEXEC_B32";
        case 65: return "S_NAND_SAVEEXEC_B32";
        case 66: return "S_NOR_SAVEEXEC_B32";
        case 67: return "S_XNOR_SAVEEXEC_B32";
        case 68: return "S_ANDN1_SAVEEXEC_B32";
        case 69: return "S_ORN1_SAVEEXEC_B32";
        case 70: return "S_ANDN1_WREXEC_B32";
        case 71: return "S_ANDN2_WREXEC_B32";
        case 73: return "S_MOVRELSD_2_B32";
        default: return nullptr;
    }
}

const char* lookup_sop2(uint32_t op) {
    // Pure GFX10 / RDNA2 SOP2 table
    switch (op) {
        case 0:  return "S_ADD_U32";
        case 1:  return "S_SUB_U32";
        case 2:  return "S_ADD_I32";
        case 3:  return "S_SUB_I32";
        case 4:  return "S_ADDC_U32";
        case 5:  return "S_SUBB_U32";
        case 6:  return "S_MIN_I32";
        case 7:  return "S_MIN_U32";
        case 8:  return "S_MAX_I32";
        case 9:  return "S_MAX_U32";
        case 10: return "S_CSELECT_B32";
        case 11: return "S_CSELECT_B64";
        case 14: return "S_AND_B32";
        case 15: return "S_AND_B64";
        case 16: return "S_OR_B32";
        case 17: return "S_OR_B64";
        case 18: return "S_XOR_B32";
        case 19: return "S_XOR_B64";
        case 20: return "S_ANDN2_B32";
        case 21: return "S_ANDN2_B64";
        case 22: return "S_ORN2_B32";
        case 23: return "S_ORN2_B64";
        case 24: return "S_NAND_B32";
        case 25: return "S_NAND_B64";
        case 26: return "S_NOR_B32";
        case 27: return "S_NOR_B64";
        case 28: return "S_XNOR_B32";
        case 29: return "S_XNOR_B64";
        case 30: return "S_LSHL_B32";
        case 31: return "S_LSHL_B64";
        case 32: return "S_LSHR_B32";
        case 33: return "S_LSHR_B64";
        case 34: return "S_ASHR_I32";
        case 35: return "S_ASHR_I64";
        case 36: return "S_BFM_B32";
        case 37: return "S_BFM_B64";
        case 38: return "S_MUL_I32";
        case 39: return "S_BFE_U32";
        case 40: return "S_BFE_I32";
        case 41: return "S_BFE_U64";
        case 42: return "S_BFE_I64";
        case 44: return "S_ABSDIFF_I32";
        case 46: return "S_LSHL1_ADD_U32";
        case 47: return "S_LSHL2_ADD_U32";
        case 48: return "S_LSHL3_ADD_U32";
        case 49: return "S_LSHL4_ADD_U32";
        case 50: return "S_PACK_LL_B32_B16";
        case 51: return "S_PACK_LH_B32_B16";
        case 52: return "S_PACK_HH_B32_B16";
        case 53: return "S_MUL_HI_U32";
        case 54: return "S_MUL_HI_I32";
        default: return nullptr;
    }
}

const char* lookup_sopc(uint32_t op) {
    switch (op) {
        case 0:  return "S_CMP_EQ_I32";
        case 1:  return "S_CMP_LG_I32";
        case 2:  return "S_CMP_GT_I32";
        case 3:  return "S_CMP_GE_I32";
        case 4:  return "S_CMP_LT_I32";
        case 5:  return "S_CMP_LE_I32";
        case 6:  return "S_CMP_EQ_U32";
        case 7:  return "S_CMP_LG_U32";
        case 8:  return "S_CMP_GT_U32";
        case 9:  return "S_CMP_GE_U32";
        case 10: return "S_CMP_LT_U32";
        case 11: return "S_CMP_LE_U32";
        case 12: return "S_BITCMP0_B32";
        case 13: return "S_BITCMP1_B32";
        case 14: return "S_BITCMP0_B64";
        case 15: return "S_BITCMP1_B64";
        case 18: return "S_CMP_EQ_U64";
        case 19: return "S_CMP_LG_U64";
        default: return nullptr;
    }
}

const char* lookup_sopk(uint32_t op) {
    switch (op) {
        case 0:  return "S_MOVK_I32";
        case 1:  return "S_VERSION";
        case 2:  return "S_CMOVK_I32";
        case 3:  return "S_CMPK_EQ_I32";
        case 4:  return "S_CMPK_LG_I32";
        case 5:  return "S_CMPK_GT_I32";
        case 6:  return "S_CMPK_GE_I32";
        case 7:  return "S_CMPK_LT_I32";
        case 8:  return "S_CMPK_LE_I32";
        case 9:  return "S_CMPK_EQ_U32";
        case 10: return "S_CMPK_LG_U32";
        case 11: return "S_CMPK_GT_U32";
        case 12: return "S_CMPK_GE_U32";
        case 13: return "S_CMPK_LT_U32";
        case 14: return "S_CMPK_LE_U32";
        case 15: return "S_ADDK_I32";
        case 16: return "S_MULK_I32";
        case 18: return "S_GETREG_B32";
        case 19: return "S_SETREG_B32";
        case 21: return "S_SETREG_IMM32_B32";
        case 22: return "S_CALL_B64";
        case 23: return "S_WAITCNT_VSCNT";
        case 24: return "S_WAITCNT_VMCNT";
        case 25: return "S_WAITCNT_EXPCNT";
        case 26: return "S_WAITCNT_LGKMCNT";
        case 27: return "S_SUBVECTOR_LOOP_BEGIN";
        case 28: return "S_SUBVECTOR_LOOP_END";
        default: return nullptr;
    }
}

const char* lookup_vopc(uint32_t op) {
    // Pure GFX10 / RDNA2 VOPC table (0x00..0xFF).
    // Bit 4 (0x10) distinguishes V_CMPX_* (writes EXEC) from V_CMP_* (writes VCC/sdst).
    const uint32_t cond   = op & 0xFu;
    const uint32_t hi     = op & 0xF0u;
    const bool     is_cmpx = (op & 0x10u) != 0u;
    if (hi == 0x00u || hi == 0x10u) {
        static constexpr const char* kF32[16] = {
            "V_CMP_F_F32", "V_CMP_LT_F32", "V_CMP_EQ_F32", "V_CMP_LE_F32",
            "V_CMP_GT_F32", "V_CMP_LG_F32", "V_CMP_GE_F32", "V_CMP_O_F32",
            "V_CMP_U_F32", "V_CMP_NGE_F32", "V_CMP_NLG_F32", "V_CMP_NGT_F32",
            "V_CMP_NLE_F32", "V_CMP_NEQ_F32", "V_CMP_NLT_F32", "V_CMP_TRU_F32"
        };
        static constexpr const char* kF32X[16] = {
            "V_CMPX_F_F32", "V_CMPX_LT_F32", "V_CMPX_EQ_F32", "V_CMPX_LE_F32",
            "V_CMPX_GT_F32", "V_CMPX_LG_F32", "V_CMPX_GE_F32", "V_CMPX_O_F32",
            "V_CMPX_U_F32", "V_CMPX_NGE_F32", "V_CMPX_NLG_F32", "V_CMPX_NGT_F32",
            "V_CMPX_NLE_F32", "V_CMPX_NEQ_F32", "V_CMPX_NLT_F32", "V_CMPX_TRU_F32"
        };
        return is_cmpx ? kF32X[cond] : kF32[cond];
    }
    if (hi == 0x20u || hi == 0x30u) {
        static constexpr const char* kF64[16] = {
            "V_CMP_F_F64", "V_CMP_LT_F64", "V_CMP_EQ_F64", "V_CMP_LE_F64",
            "V_CMP_GT_F64", "V_CMP_LG_F64", "V_CMP_GE_F64", "V_CMP_O_F64",
            "V_CMP_U_F64", "V_CMP_NGE_F64", "V_CMP_NLG_F64", "V_CMP_NGT_F64",
            "V_CMP_NLE_F64", "V_CMP_NEQ_F64", "V_CMP_NLT_F64", "V_CMP_TRU_F64"
        };
        static constexpr const char* kF64X[16] = {
            "V_CMPX_F_F64", "V_CMPX_LT_F64", "V_CMPX_EQ_F64", "V_CMPX_LE_F64",
            "V_CMPX_GT_F64", "V_CMPX_LG_F64", "V_CMPX_GE_F64", "V_CMPX_O_F64",
            "V_CMPX_U_F64", "V_CMPX_NGE_F64", "V_CMPX_NLG_F64", "V_CMPX_NGT_F64",
            "V_CMPX_NLE_F64", "V_CMPX_NEQ_F64", "V_CMPX_NLT_F64", "V_CMPX_TRU_F64"
        };
        return is_cmpx ? kF64X[cond] : kF64[cond];
    }
    if (hi == 0x80u || hi == 0x90u) {
        if (cond == 8u) return is_cmpx ? "V_CMPX_CLASS_F32" : "V_CMP_CLASS_F32";
        if (cond < 8u) {
            static constexpr const char* kI32[8] = {
                "V_CMP_F_I32", "V_CMP_LT_I32", "V_CMP_EQ_I32", "V_CMP_LE_I32",
                "V_CMP_GT_I32", "V_CMP_NE_I32", "V_CMP_GE_I32", "V_CMP_T_I32"
            };
            static constexpr const char* kI32X[8] = {
                "V_CMPX_F_I32", "V_CMPX_LT_I32", "V_CMPX_EQ_I32", "V_CMPX_LE_I32",
                "V_CMPX_GT_I32", "V_CMPX_NE_I32", "V_CMPX_GE_I32", "V_CMPX_T_I32"
            };
            return is_cmpx ? kI32X[cond] : kI32[cond];
        }
        if (cond == 15u) return is_cmpx ? "V_CMPX_CLASS_F16" : "V_CMP_CLASS_F16";
        static constexpr const char* kI16[6] = {
            "V_CMP_LT_I16", "V_CMP_EQ_I16", "V_CMP_LE_I16",
            "V_CMP_GT_I16", "V_CMP_NE_I16", "V_CMP_GE_I16"
        };
        static constexpr const char* kI16X[6] = {
            "V_CMPX_LT_I16", "V_CMPX_EQ_I16", "V_CMPX_LE_I16",
            "V_CMPX_GT_I16", "V_CMPX_NE_I16", "V_CMPX_GE_I16"
        };
        return is_cmpx ? kI16X[cond - 9u] : kI16[cond - 9u];
    }
    if (hi == 0xA0u || hi == 0xB0u) {
        if (cond == 8u) return is_cmpx ? "V_CMPX_CLASS_F64" : "V_CMP_CLASS_F64";
        if (cond < 8u) {
            static constexpr const char* kI64[8] = {
                "V_CMP_F_I64", "V_CMP_LT_I64", "V_CMP_EQ_I64", "V_CMP_LE_I64",
                "V_CMP_GT_I64", "V_CMP_NE_I64", "V_CMP_GE_I64", "V_CMP_T_I64"
            };
            static constexpr const char* kI64X[8] = {
                "V_CMPX_F_I64", "V_CMPX_LT_I64", "V_CMPX_EQ_I64", "V_CMPX_LE_I64",
                "V_CMPX_GT_I64", "V_CMPX_NE_I64", "V_CMPX_GE_I64", "V_CMPX_T_I64"
            };
            return is_cmpx ? kI64X[cond] : kI64[cond];
        }
        if (cond >= 9u && cond <= 14u) {
            static constexpr const char* kU16[6] = {
                "V_CMP_LT_U16", "V_CMP_EQ_U16", "V_CMP_LE_U16",
                "V_CMP_GT_U16", "V_CMP_NE_U16", "V_CMP_GE_U16"
            };
            static constexpr const char* kU16X[6] = {
                "V_CMPX_LT_U16", "V_CMPX_EQ_U16", "V_CMPX_LE_U16",
                "V_CMPX_GT_U16", "V_CMPX_NE_U16", "V_CMPX_GE_U16"
            };
            return is_cmpx ? kU16X[cond - 9u] : kU16[cond - 9u];
        }
    }
    if (hi == 0xC0u || hi == 0xD0u) {
        if (cond < 8u) {
            static constexpr const char* kU32[8] = {
                "V_CMP_F_U32", "V_CMP_LT_U32", "V_CMP_EQ_U32", "V_CMP_LE_U32",
                "V_CMP_GT_U32", "V_CMP_NE_U32", "V_CMP_GE_U32", "V_CMP_T_U32"
            };
            static constexpr const char* kU32X[8] = {
                "V_CMPX_F_U32", "V_CMPX_LT_U32", "V_CMPX_EQ_U32", "V_CMPX_LE_U32",
                "V_CMPX_GT_U32", "V_CMPX_NE_U32", "V_CMPX_GE_U32", "V_CMPX_T_U32"
            };
            return is_cmpx ? kU32X[cond] : kU32[cond];
        }
        static constexpr const char* kF16Lo[8] = {
            "V_CMP_F_F16", "V_CMP_LT_F16", "V_CMP_EQ_F16", "V_CMP_LE_F16",
            "V_CMP_GT_F16", "V_CMP_LG_F16", "V_CMP_GE_F16", "V_CMP_O_F16"
        };
        static constexpr const char* kF16LoX[8] = {
            "V_CMPX_F_F16", "V_CMPX_LT_F16", "V_CMPX_EQ_F16", "V_CMPX_LE_F16",
            "V_CMPX_GT_F16", "V_CMPX_LG_F16", "V_CMPX_GE_F16", "V_CMPX_O_F16"
        };
        return is_cmpx ? kF16LoX[cond - 8u] : kF16Lo[cond - 8u];
    }
    if (hi == 0xE0u || hi == 0xF0u) {
        if (cond < 8u) {
            static constexpr const char* kU64[8] = {
                "V_CMP_F_U64", "V_CMP_LT_U64", "V_CMP_EQ_U64", "V_CMP_LE_U64",
                "V_CMP_GT_U64", "V_CMP_NE_U64", "V_CMP_GE_U64", "V_CMP_T_U64"
            };
            static constexpr const char* kU64X[8] = {
                "V_CMPX_F_U64", "V_CMPX_LT_U64", "V_CMPX_EQ_U64", "V_CMPX_LE_U64",
                "V_CMPX_GT_U64", "V_CMPX_NE_U64", "V_CMPX_GE_U64", "V_CMPX_T_U64"
            };
            return is_cmpx ? kU64X[cond] : kU64[cond];
        }
        static constexpr const char* kF16Hi[8] = {
            "V_CMP_U_F16", "V_CMP_NGE_F16", "V_CMP_NLG_F16", "V_CMP_NGT_F16",
            "V_CMP_NLE_F16", "V_CMP_NEQ_F16", "V_CMP_NLT_F16", "V_CMP_TRU_F16"
        };
        static constexpr const char* kF16HiX[8] = {
            "V_CMPX_U_F16", "V_CMPX_NGE_F16", "V_CMPX_NLG_F16", "V_CMPX_NGT_F16",
            "V_CMPX_NLE_F16", "V_CMPX_NEQ_F16", "V_CMPX_NLT_F16", "V_CMPX_TRU_F16"
        };
        return is_cmpx ? kF16HiX[cond - 8u] : kF16Hi[cond - 8u];
    }
    return is_cmpx ? "V_CMPX_OTHER" : "V_CMP_OTHER";
}

const char* lookup_vop1(uint32_t op) {
    // Pure GFX10 / RDNA2 VOP1 table (LLVM VOP1Instructions.td)
    switch (op) {
        case 0:   return "V_NOP";
        case 1:   return "V_MOV_B32";
        case 2:   return "V_READFIRSTLANE_B32";
        case 3:   return "V_CVT_I32_F64";
        case 4:   return "V_CVT_F64_I32";
        case 5:   return "V_CVT_F32_I32";
        case 6:   return "V_CVT_F32_U32";
        case 7:   return "V_CVT_U32_F32";
        case 8:   return "V_CVT_I32_F32";
        case 10:  return "V_CVT_F16_F32";
        case 11:  return "V_CVT_F32_F16";
        case 12:  return "V_CVT_RPI_I32_F32";
        case 13:  return "V_CVT_FLR_I32_F32";
        case 14:  return "V_CVT_OFF_F32_I4";
        case 15:  return "V_CVT_F32_F64";
        case 16:  return "V_CVT_F64_F32";
        case 17:  return "V_CVT_F32_UBYTE0";
        case 18:  return "V_CVT_F32_UBYTE1";
        case 19:  return "V_CVT_F32_UBYTE2";
        case 20:  return "V_CVT_F32_UBYTE3";
        case 21:  return "V_CVT_U32_F64";
        case 22:  return "V_CVT_F64_U32";
        case 23:  return "V_TRUNC_F64";
        case 24:  return "V_CEIL_F64";
        case 25:  return "V_RNDNE_F64";
        case 26:  return "V_FLOOR_F64";
        case 27:  return "V_PIPEFLUSH";
        case 32:  return "V_FRACT_F32";
        case 33:  return "V_TRUNC_F32";
        case 34:  return "V_CEIL_F32";
        case 35:  return "V_RNDNE_F32";
        case 36:  return "V_FLOOR_F32";
        case 37:  return "V_EXP_F32";
        case 39:  return "V_LOG_F32";
        case 42:  return "V_RCP_F32";
        case 43:  return "V_RCP_IFLAG_F32";
        case 46:  return "V_RSQ_F32";
        case 47:  return "V_RCP_F64";
        case 49:  return "V_RSQ_F64";
        case 51:  return "V_SQRT_F32";
        case 52:  return "V_SQRT_F64";
        case 53:  return "V_SIN_F32";
        case 54:  return "V_COS_F32";
        case 55:  return "V_NOT_B32";
        case 56:  return "V_BFREV_B32";
        case 57:  return "V_FFBH_U32";
        case 58:  return "V_FFBL_B32";
        case 59:  return "V_FFBH_I32";
        case 60:  return "V_FREXP_EXP_I32_F64";
        case 61:  return "V_FREXP_MANT_F64";
        case 62:  return "V_FRACT_F64";
        case 63:  return "V_FREXP_EXP_I32_F32";
        case 64:  return "V_FREXP_MANT_F32";
        case 65:  return "V_CLREXCP";
        case 66:  return "V_MOVRELD_B32";
        case 67:  return "V_MOVRELS_B32";
        case 68:  return "V_MOVRELSD_B32";
        case 72:  return "V_MOVRELSD_2_B32";
        case 80:  return "V_CVT_F16_U16";
        case 81:  return "V_CVT_F16_I16";
        case 82:  return "V_CVT_U16_F16";
        case 83:  return "V_CVT_I16_F16";
        case 84:  return "V_RCP_F16";
        case 85:  return "V_SQRT_F16";
        case 86:  return "V_RSQ_F16";
        case 87:  return "V_LOG_F16";
        case 88:  return "V_EXP_F16";
        case 89:  return "V_FREXP_MANT_F16";
        case 90:  return "V_FREXP_EXP_I16_F16";
        case 91:  return "V_FLOOR_F16";
        case 92:  return "V_CEIL_F16";
        case 93:  return "V_TRUNC_F16";
        case 94:  return "V_RNDNE_F16";
        case 95:  return "V_FRACT_F16";
        case 96:  return "V_SIN_F16";
        case 97:  return "V_COS_F16";
        case 98:  return "V_SAT_PK_U8_I16";
        case 99:  return "V_CVT_NORM_I16_F16";
        case 100: return "V_CVT_NORM_U16_F16";
        case 101: return "V_SWAP_B32";
        case 104: return "V_SWAPREL_B32";
        default:  return nullptr;
    }
}

const char* lookup_vop2(uint32_t op) {
    // Pure GFX10 / RDNA2 VOP2 table (LLVM VOP2Instructions.td)
    switch (op) {
        case 1:  return "V_CNDMASK_B32";
        case 2:  return "V_DOT2C_F32_F16";
        case 3:  return "V_ADD_F32";
        case 4:  return "V_SUB_F32";
        case 5:  return "V_SUBREV_F32";
        case 6:  return "V_FMAC_DX9_ZERO_F32";
        case 7:  return "V_MUL_DX9_ZERO_F32";
        case 8:  return "V_MUL_F32";
        case 9:  return "V_MUL_I32_I24";
        case 10: return "V_MUL_HI_I32_I24";
        case 11: return "V_MUL_U32_U24";
        case 12: return "V_MUL_HI_U32_U24";
        case 13: return "V_DOT4C_I32_I8";
        case 15: return "V_MIN_F32";
        case 16: return "V_MAX_F32";
        case 17: return "V_MIN_I32";
        case 18: return "V_MAX_I32";
        case 19: return "V_MIN_U32";
        case 20: return "V_MAX_U32";
        case 22: return "V_LSHRREV_B32";
        case 24: return "V_ASHRREV_I32";
        case 26: return "V_LSHLREV_B32";
        case 27: return "V_AND_B32";
        case 28: return "V_OR_B32";
        case 29: return "V_XOR_B32";
        case 30: return "V_XNOR_B32";
        case 31: return "V_MAC_F32";
        case 32: return "V_MADMK_F32";
        case 33: return "V_MADAK_F32";
        case 37: return "V_ADD_NC_U32";
        case 38: return "V_SUB_NC_U32";
        case 39: return "V_SUBREV_NC_U32";
        case 40: return "V_ADD_CO_CI_U32";
        case 41: return "V_SUB_CO_CI_U32";
        case 42: return "V_SUBREV_CO_CI_U32";
        case 43: return "V_FMAC_F32";
        case 44: return "V_FMAMK_F32";
        case 45: return "V_FMAAK_F32";
        case 47: return "V_CVT_PKRTZ_F16_F32";
        case 50: return "V_ADD_F16";
        case 51: return "V_SUB_F16";
        case 52: return "V_SUBREV_F16";
        case 53: return "V_MUL_F16";
        case 54: return "V_FMAC_F16";
        case 55: return "V_FMAMK_F16";
        case 56: return "V_FMAAK_F16";
        case 57: return "V_MAX_F16";
        case 58: return "V_MIN_F16";
        case 59: return "V_LDEXP_F16";
        case 60: return "V_PK_FMAC_F16";
        default: return nullptr;
    }
}

const char* lookup_vop3(uint32_t op) {
    // Pure GFX10 / RDNA2 VOP3 table (LLVM VOP3Instructions.td)
    if (op < 256u) {
        return lookup_vopc(op);
    }
    if (op >= 256u && op < 320u) {
        return lookup_vop2(op - 256u);
    }
    if (op >= 384u && op < 512u) {
        if (const char* v1 = lookup_vop1(op - 384u)) return v1;
    }
    switch (op) {
        case 320: return "V_MAD_LEGACY_F32";
        case 321: return "V_MAD_F32";
        case 322: return "V_MAD_I32_I24";
        case 323: return "V_MAD_U32_U24";
        case 324: return "V_CUBEID_F32";
        case 325: return "V_CUBESC_F32";
        case 326: return "V_CUBETC_F32";
        case 327: return "V_CUBEMA_F32";
        case 328: return "V_BFE_U32";
        case 329: return "V_BFE_I32";
        case 330: return "V_BFI_B32";
        case 331: return "V_FMA_F32";
        case 332: return "V_FMA_F64";
        case 333: return "V_LERP_U8";
        case 334: return "V_ALIGNBIT_B32";
        case 335: return "V_ALIGNBYTE_B32";
        case 336: return "V_MULLIT_F32";
        case 337: return "V_MIN3_F32";
        case 338: return "V_MIN3_I32";
        case 339: return "V_MIN3_U32";
        case 340: return "V_MAX3_F32";
        case 341: return "V_MAX3_I32";
        case 342: return "V_MAX3_U32";
        case 343: return "V_MED3_F32";
        case 344: return "V_MED3_I32";
        case 345: return "V_MED3_U32";
        case 346: return "V_SAD_U8";
        case 347: return "V_SAD_HI_U8";
        case 348: return "V_SAD_U16";
        case 349: return "V_SAD_U32";
        case 350: return "V_CVT_PK_U8_F32";
        case 351: return "V_DIV_FIXUP_F32";
        case 352: return "V_DIV_FIXUP_F64";
        case 356: return "V_ADD_F64";
        case 357: return "V_MUL_F64";
        case 358: return "V_MIN_F64";
        case 359: return "V_MAX_F64";
        case 360: return "V_LDEXP_F64";
        case 361: return "V_MUL_LO_U32";
        case 362: return "V_MUL_HI_U32";
        case 363: return "V_MUL_LO_I32";
        case 364: return "V_MUL_HI_I32";
        case 365: return "V_DIV_SCALE_F32";
        case 366: return "V_DIV_SCALE_F64";
        case 367: return "V_DIV_FMAS_F32";
        case 368: return "V_DIV_FMAS_F64";
        case 369: return "V_MSAD_U8";
        case 370: return "V_QSAD_PK_U16_U8";
        case 371: return "V_MQSAD_PK_U16_U8";
        case 372: return "V_TRIG_PREOP_F64";
        case 373: return "V_MQSAD_U32_U8";
        case 374: return "V_MAD_U64_U32";
        case 375: return "V_MAD_I64_I32";
        case 376: return "V_XOR3_B32";
        case 512: return "V_INTERP_P1_F32";
        case 513: return "V_INTERP_P2_F32";
        case 514: return "V_INTERP_MOV_F32";
        case 767: return "V_LSHLREV_B64";
        case 768: return "V_LSHRREV_B64";
        case 769: return "V_ASHRREV_I64";
        case 771: return "V_ADD_NC_U16";
        case 772: return "V_SUB_NC_U16";
        case 773: return "V_MUL_LO_U16";
        case 775: return "V_LSHRREV_B16";
        case 776: return "V_ASHRREV_I16";
        case 777: return "V_MAX_U16";
        case 778: return "V_MAX_I16";
        case 779: return "V_MIN_U16";
        case 780: return "V_MIN_I16";
        case 781: return "V_ADD_NC_I16";
        case 782: return "V_SUB_NC_I16";
        case 783: return "V_ADD_CO_U32";
        case 784: return "V_SUB_CO_U32";
        case 785: return "V_PACK_B32_F16";
        case 786: return "V_CVT_PKNORM_I16_F16";
        case 787: return "V_CVT_PKNORM_U16_F16";
        case 788: return "V_LSHLREV_B16";
        case 793: return "V_SUBREV_CO_U32";
        case 832: return "V_MAD_U16";
        case 834: return "V_INTERP_P1LL_F16";
        case 835: return "V_INTERP_P1LV_F16";
        case 836: return "V_PERM_B32";
        case 837: return "V_XAD_U32";
        case 838: return "V_LSHL_ADD_U32";
        case 839: return "V_ADD_LSHL_U32";
        case 843: return "V_FMA_F16";
        case 849: return "V_MIN3_F16";
        case 850: return "V_MIN3_I16";
        case 851: return "V_MIN3_U16";
        case 852: return "V_MAX3_F16";
        case 853: return "V_MAX3_I16";
        case 854: return "V_MAX3_U16";
        case 855: return "V_MED3_F16";
        case 856: return "V_MED3_I16";
        case 857: return "V_MED3_U16";
        case 858: return "V_INTERP_P2_F16";
        case 862: return "V_MAD_I16";
        case 863: return "V_DIV_FIXUP_F16";
        case 864: return "V_READLANE_B32";
        case 865: return "V_WRITELANE_B32";
        case 866: return "V_LDEXP_F32";
        case 867: return "V_BFM_B32";
        case 868: return "V_BCNT_U32_B32";
        case 869: return "V_MBCNT_LO_U32_B32";
        case 870: return "V_MBCNT_HI_U32_B32";
        case 872: return "V_CVT_PKNORM_I16_F32";
        case 873: return "V_CVT_PKNORM_U16_F32";
        case 874: return "V_CVT_PK_U16_U32";
        case 875: return "V_CVT_PK_I16_I32";
        case 877: return "V_ADD3_U32";
        case 879: return "V_LSHL_OR_B32";
        case 881: return "V_AND_OR_B32";
        case 882: return "V_OR3_B32";
        case 883: return "V_MAD_U32_U16";
        case 885: return "V_MAD_I32_I16";
        case 886: return "V_SUB_NC_I32";
        // RDNA2 (GFX10.1 / GFX10.3) VOP3: 0x377 (887) = V_PERMLANE16_B32, 0x378 (888) = V_PERMLANEX16_B32
        case 887: return "V_PERMLANE16_B32";
        case 888: return "V_PERMLANEX16_B32";
        case 895: return "V_ADD_NC_I32";
        default:  return nullptr;
    }
}

const char* lookup_vop3p(uint32_t op) {
    switch (op) {
        case 0:  return "V_PK_MAD_I16";
        case 1:  return "V_PK_MUL_LO_U16";
        case 2:  return "V_PK_ADD_I16";
        case 3:  return "V_PK_SUB_I16";
        case 4:  return "V_PK_LSHLREV_B16";
        case 5:  return "V_PK_LSHRREV_B16";
        case 6:  return "V_PK_ASHRREV_I16";
        case 7:  return "V_PK_MAX_I16";
        case 8:  return "V_PK_MIN_I16";
        case 9:  return "V_PK_MAD_U16";
        case 10: return "V_PK_ADD_U16";
        case 11: return "V_PK_SUB_U16";
        case 12: return "V_PK_MAX_U16";
        case 13: return "V_PK_MIN_U16";
        case 14: return "V_PK_FMA_F16";
        case 15: return "V_PK_ADD_F16";
        case 16: return "V_PK_MUL_F16";
        case 17: return "V_PK_MIN_F16";
        case 18: return "V_PK_MAX_F16";
        case 19: return "V_DOT2_F32_F16";
        case 20: return "V_DOT2_I32_I16";
        case 21: return "V_DOT2_U32_U16";
        case 22: return "V_DOT4_I32_I8";
        case 23: return "V_DOT4_U32_U8";
        case 24: return "V_DOT8_I32_I4";
        case 25: return "V_DOT8_U32_U4";
        case 32: return "V_FMA_MIX_F32";
        case 33: return "V_FMA_MIXLO_F16";
        case 34: return "V_FMA_MIXHI_F16";
        default: return nullptr;
    }
}

const char* lookup_smem(uint32_t op) {
    // Pure GFX10 / RDNA2 SMEM table
    switch (op) {
        case 0:  return "S_LOAD_DWORD";
        case 1:  return "S_LOAD_DWORDX2";
        case 2:  return "S_LOAD_DWORDX4";
        case 3:  return "S_LOAD_DWORDX8";
        case 4:  return "S_LOAD_DWORDX16";
        case 8:  return "S_BUFFER_LOAD_DWORD";
        case 9:  return "S_BUFFER_LOAD_DWORDX2";
        case 10: return "S_BUFFER_LOAD_DWORDX4";
        case 11: return "S_BUFFER_LOAD_DWORDX8";
        case 12: return "S_BUFFER_LOAD_DWORDX16";
        case 16: return "S_STORE_DWORD";
        case 17: return "S_STORE_DWORDX2";
        case 18: return "S_STORE_DWORDX4";
        case 24: return "S_BUFFER_STORE_DWORD";
        case 25: return "S_BUFFER_STORE_DWORDX2";
        case 26: return "S_BUFFER_STORE_DWORDX4";
        case 31: return "S_GL1_INV";
        case 32: return "S_DCACHE_INV";
        case 33: return "S_DCACHE_WB";
        case 34: return "S_DCACHE_WB_VOL";
        case 36: return "S_MEMTIME";
        case 37: return "S_MEMREALTIME";
        case 38: return "S_ATC_PROBE";
        case 39: return "S_ATC_PROBE_BUFFER";
        case 40: return "S_GET_WAVEID_IN_WORKGROUP";
        default: return nullptr;
    }
}

const char* lookup_mubuf(uint32_t op) {
    // Pure GFX10 / RDNA2 MUBUF table
    switch (op) {
        case 0:   return "BUFFER_LOAD_FORMAT_X";
        case 1:   return "BUFFER_LOAD_FORMAT_XY";
        case 2:   return "BUFFER_LOAD_FORMAT_XYZ";
        case 3:   return "BUFFER_LOAD_FORMAT_XYZW";
        case 4:   return "BUFFER_STORE_FORMAT_X";
        case 5:   return "BUFFER_STORE_FORMAT_XY";
        case 6:   return "BUFFER_STORE_FORMAT_XYZ";
        case 7:   return "BUFFER_STORE_FORMAT_XYZW";
        case 8:   return "BUFFER_LOAD_UBYTE";
        case 9:   return "BUFFER_LOAD_SBYTE";
        case 10:  return "BUFFER_LOAD_USHORT";
        case 11:  return "BUFFER_LOAD_SSHORT";
        case 12:  return "BUFFER_LOAD_DWORD";
        case 13:  return "BUFFER_LOAD_DWORDX2";
        case 14:  return "BUFFER_LOAD_DWORDX4";
        case 15:  return "BUFFER_LOAD_DWORDX3";
        case 24:  return "BUFFER_STORE_BYTE";
        case 25:  return "BUFFER_STORE_BYTE_D16_HI";
        case 26:  return "BUFFER_STORE_SHORT";
        case 27:  return "BUFFER_STORE_SHORT_D16_HI";
        case 28:  return "BUFFER_STORE_DWORD";
        case 29:  return "BUFFER_STORE_DWORDX2";
        case 30:  return "BUFFER_STORE_DWORDX4";
        case 31:  return "BUFFER_STORE_DWORDX3";
        case 32:  return "BUFFER_LOAD_UBYTE_D16";
        case 33:  return "BUFFER_LOAD_UBYTE_D16_HI";
        case 34:  return "BUFFER_LOAD_SBYTE_D16";
        case 35:  return "BUFFER_LOAD_SBYTE_D16_HI";
        case 36:  return "BUFFER_LOAD_SHORT_D16";
        case 37:  return "BUFFER_LOAD_SHORT_D16_HI";
        case 38:  return "BUFFER_LOAD_FORMAT_D16_HI_X";
        case 39:  return "BUFFER_STORE_FORMAT_D16_HI_X";
        case 48:  return "BUFFER_ATOMIC_SWAP";
        case 49:  return "BUFFER_ATOMIC_CMPSWAP";
        case 50:  return "BUFFER_ATOMIC_ADD";
        case 51:  return "BUFFER_ATOMIC_SUB";
        case 52:  return "BUFFER_ATOMIC_CSUB";
        case 53:  return "BUFFER_ATOMIC_SMIN";
        case 54:  return "BUFFER_ATOMIC_UMIN";
        case 55:  return "BUFFER_ATOMIC_SMAX";
        case 56:  return "BUFFER_ATOMIC_UMAX";
        case 57:  return "BUFFER_ATOMIC_AND";
        case 58:  return "BUFFER_ATOMIC_OR";
        case 59:  return "BUFFER_ATOMIC_XOR";
        case 60:  return "BUFFER_ATOMIC_INC";
        case 61:  return "BUFFER_ATOMIC_DEC";
        case 62:  return "BUFFER_ATOMIC_FCMPSWAP";
        case 63:  return "BUFFER_ATOMIC_FMIN";
        case 64:  return "BUFFER_ATOMIC_FMAX";
        case 80:  return "BUFFER_ATOMIC_SWAP_X2";
        case 81:  return "BUFFER_ATOMIC_CMPSWAP_X2";
        case 82:  return "BUFFER_ATOMIC_ADD_X2";
        case 83:  return "BUFFER_ATOMIC_SUB_X2";
        case 85:  return "BUFFER_ATOMIC_SMIN_X2";
        case 86:  return "BUFFER_ATOMIC_UMIN_X2";
        case 87:  return "BUFFER_ATOMIC_SMAX_X2";
        case 88:  return "BUFFER_ATOMIC_UMAX_X2";
        case 89:  return "BUFFER_ATOMIC_AND_X2";
        case 90:  return "BUFFER_ATOMIC_OR_X2";
        case 91:  return "BUFFER_ATOMIC_XOR_X2";
        case 92:  return "BUFFER_ATOMIC_INC_X2";
        case 93:  return "BUFFER_ATOMIC_DEC_X2";
        case 113: return "BUFFER_GL0_INV";
        case 114: return "BUFFER_GL1_INV";
        case 128: return "BUFFER_LOAD_FORMAT_D16_X";
        case 129: return "BUFFER_LOAD_FORMAT_D16_XY";
        case 130: return "BUFFER_LOAD_FORMAT_D16_XYZ";
        case 131: return "BUFFER_LOAD_FORMAT_D16_XYZW";
        case 132: return "BUFFER_STORE_FORMAT_D16_X";
        case 133: return "BUFFER_STORE_FORMAT_D16_XY";
        case 134: return "BUFFER_STORE_FORMAT_D16_XYZ";
        case 135: return "BUFFER_STORE_FORMAT_D16_XYZW";
        default:  return nullptr;
    }
}

const char* lookup_mtbuf(uint32_t op) {
    switch (op) {
        case 0:  return "TBUFFER_LOAD_FORMAT_X";
        case 1:  return "TBUFFER_LOAD_FORMAT_XY";
        case 2:  return "TBUFFER_LOAD_FORMAT_XYZ";
        case 3:  return "TBUFFER_LOAD_FORMAT_XYZW";
        case 4:  return "TBUFFER_STORE_FORMAT_X";
        case 5:  return "TBUFFER_STORE_FORMAT_XY";
        case 6:  return "TBUFFER_STORE_FORMAT_XYZ";
        case 7:  return "TBUFFER_STORE_FORMAT_XYZW";
        case 8:  return "TBUFFER_LOAD_FORMAT_D16_X";
        case 9:  return "TBUFFER_LOAD_FORMAT_D16_XY";
        case 10: return "TBUFFER_LOAD_FORMAT_D16_XYZ";
        case 11: return "TBUFFER_LOAD_FORMAT_D16_XYZW";
        case 12: return "TBUFFER_STORE_FORMAT_D16_X";
        case 13: return "TBUFFER_STORE_FORMAT_D16_XY";
        case 14: return "TBUFFER_STORE_FORMAT_D16_XYZ";
        case 15: return "TBUFFER_STORE_FORMAT_D16_XYZW";
        default: return nullptr;
    }
}

const char* lookup_mimg(uint32_t op) {
    // Pure GFX10 / RDNA2 MIMG table (op = ((w0>>18)&0x7F) | ((w0&1)<<7))
    switch (op) {
        case 0:   return "IMAGE_LOAD";
        case 1:   return "IMAGE_LOAD_MIP";
        case 2:   return "IMAGE_LOAD_PCK";
        case 3:   return "IMAGE_LOAD_PCK_SGN";
        case 4:   return "IMAGE_LOAD_MIP_PCK";
        case 5:   return "IMAGE_LOAD_MIP_PCK_SGN";
        case 8:   return "IMAGE_STORE";
        case 9:   return "IMAGE_STORE_MIP";
        case 10:  return "IMAGE_STORE_PCK";
        case 11:  return "IMAGE_STORE_MIP_PCK";
        case 14:  return "IMAGE_GET_RESINFO";
        case 15:  return "IMAGE_ATOMIC_SWAP";
        case 16:  return "IMAGE_ATOMIC_CMPSWAP";
        case 17:  return "IMAGE_ATOMIC_ADD";
        case 18:  return "IMAGE_ATOMIC_SUB";
        case 20:  return "IMAGE_ATOMIC_SMIN";
        case 21:  return "IMAGE_ATOMIC_UMIN";
        case 22:  return "IMAGE_ATOMIC_SMAX";
        case 23:  return "IMAGE_ATOMIC_UMAX";
        case 24:  return "IMAGE_ATOMIC_AND";
        case 25:  return "IMAGE_ATOMIC_OR";
        case 26:  return "IMAGE_ATOMIC_XOR";
        case 27:  return "IMAGE_ATOMIC_INC";
        case 28:  return "IMAGE_ATOMIC_DEC";
        case 29:  return "IMAGE_ATOMIC_FCMPSWAP";
        case 30:  return "IMAGE_ATOMIC_FMIN";
        case 31:  return "IMAGE_ATOMIC_FMAX";
        case 32:  return "IMAGE_SAMPLE";
        case 33:  return "IMAGE_SAMPLE_CL";
        case 34:  return "IMAGE_SAMPLE_D";
        case 35:  return "IMAGE_SAMPLE_D_CL";
        case 36:  return "IMAGE_SAMPLE_L";
        case 37:  return "IMAGE_SAMPLE_B";
        case 38:  return "IMAGE_SAMPLE_B_CL";
        case 39:  return "IMAGE_SAMPLE_LZ";
        case 40:  return "IMAGE_SAMPLE_C";
        case 41:  return "IMAGE_SAMPLE_C_CL";
        case 42:  return "IMAGE_SAMPLE_C_D";
        case 43:  return "IMAGE_SAMPLE_C_D_CL";
        case 44:  return "IMAGE_SAMPLE_C_L";
        case 45:  return "IMAGE_SAMPLE_C_B";
        case 46:  return "IMAGE_SAMPLE_C_B_CL";
        case 47:  return "IMAGE_SAMPLE_C_LZ";
        case 48:  return "IMAGE_SAMPLE_O";
        case 49:  return "IMAGE_SAMPLE_CL_O";
        case 50:  return "IMAGE_SAMPLE_D_O";
        case 51:  return "IMAGE_SAMPLE_D_CL_O";
        case 52:  return "IMAGE_SAMPLE_L_O";
        case 53:  return "IMAGE_SAMPLE_B_O";
        case 54:  return "IMAGE_SAMPLE_B_CL_O";
        case 55:  return "IMAGE_SAMPLE_LZ_O";
        case 56:  return "IMAGE_SAMPLE_C_O";
        case 57:  return "IMAGE_SAMPLE_C_CL_O";
        case 58:  return "IMAGE_SAMPLE_C_D_O";
        case 59:  return "IMAGE_SAMPLE_C_D_CL_O";
        case 60:  return "IMAGE_SAMPLE_C_L_O";
        case 61:  return "IMAGE_SAMPLE_C_B_O";
        case 62:  return "IMAGE_SAMPLE_C_B_CL_O";
        case 63:  return "IMAGE_SAMPLE_C_LZ_O";
        case 64:  return "IMAGE_GATHER4";
        case 65:  return "IMAGE_GATHER4_CL";
        case 68:  return "IMAGE_GATHER4_L";
        case 69:  return "IMAGE_GATHER4_B";
        case 70:  return "IMAGE_GATHER4_B_CL";
        case 71:  return "IMAGE_GATHER4_LZ";
        case 72:  return "IMAGE_GATHER4_C";
        case 73:  return "IMAGE_GATHER4_C_CL";
        case 76:  return "IMAGE_GATHER4_C_L";
        case 77:  return "IMAGE_GATHER4_C_B";
        case 78:  return "IMAGE_GATHER4_C_B_CL";
        case 79:  return "IMAGE_GATHER4_C_LZ";
        case 80:  return "IMAGE_GATHER4_O";
        case 81:  return "IMAGE_GATHER4_CL_O";
        case 84:  return "IMAGE_GATHER4_L_O";
        case 85:  return "IMAGE_GATHER4_B_O";
        case 86:  return "IMAGE_GATHER4_B_CL_O";
        case 87:  return "IMAGE_GATHER4_LZ_O";
        case 88:  return "IMAGE_GATHER4_C_O";
        case 89:  return "IMAGE_GATHER4_C_CL_O";
        case 92:  return "IMAGE_GATHER4_C_L_O";
        case 93:  return "IMAGE_GATHER4_C_B_O";
        case 94:  return "IMAGE_GATHER4_C_B_CL_O";
        case 95:  return "IMAGE_GATHER4_C_LZ_O";
        case 96:  return "IMAGE_GET_LOD";
        case 97:  return "IMAGE_GATHER4H";
        case 128: return "IMAGE_MSAA_LOAD";
        case 162: return "IMAGE_SAMPLE_D_G16";
        case 163: return "IMAGE_SAMPLE_D_CL_G16";
        case 170: return "IMAGE_SAMPLE_C_D_G16";
        case 171: return "IMAGE_SAMPLE_C_D_CL_G16";
        case 178: return "IMAGE_SAMPLE_D_O_G16";
        case 179: return "IMAGE_SAMPLE_D_CL_O_G16";
        case 186: return "IMAGE_SAMPLE_C_D_O_G16";
        case 187: return "IMAGE_SAMPLE_C_D_CL_O_G16";
        case 230: return "IMAGE_BVH_INTERSECT_RAY";
        case 231: return "IMAGE_BVH64_INTERSECT_RAY";
        default:  return nullptr;
    }
}

const char* lookup_ds(uint32_t op) {
    // Pure GFX10 / RDNA2 DS (LDS/GDS) table (op = (w0 >> 18) & 0xFF)
    switch (op) {
        case 0:   return "DS_ADD_U32";
        case 1:   return "DS_SUB_U32";
        case 2:   return "DS_RSUB_U32";
        case 3:   return "DS_INC_U32";
        case 4:   return "DS_DEC_U32";
        case 5:   return "DS_MIN_I32";
        case 6:   return "DS_MAX_I32";
        case 7:   return "DS_MIN_U32";
        case 8:   return "DS_MAX_U32";
        case 9:   return "DS_AND_B32";
        case 10:  return "DS_OR_B32";
        case 11:  return "DS_XOR_B32";
        case 12:  return "DS_MSKOR_B32";
        case 13:  return "DS_WRITE_B32";
        case 14:  return "DS_WRITE2_B32";
        case 15:  return "DS_WRITE2ST64_B32";
        case 16:  return "DS_CMPST_B32";
        case 17:  return "DS_CMPST_F32";
        case 18:  return "DS_MIN_F32";
        case 19:  return "DS_MAX_F32";
        case 20:  return "DS_NOP";
        case 21:  return "DS_ADD_F32";
        case 30:  return "DS_WRITE_B8";
        case 31:  return "DS_WRITE_B16";
        case 32:  return "DS_ADD_RTN_U32";
        case 33:  return "DS_SUB_RTN_U32";
        case 34:  return "DS_RSUB_RTN_U32";
        case 35:  return "DS_INC_RTN_U32";
        case 36:  return "DS_DEC_RTN_U32";
        case 37:  return "DS_MIN_RTN_I32";
        case 38:  return "DS_MAX_RTN_I32";
        case 39:  return "DS_MIN_RTN_U32";
        case 40:  return "DS_MAX_RTN_U32";
        case 41:  return "DS_AND_RTN_B32";
        case 42:  return "DS_OR_RTN_B32";
        case 43:  return "DS_XOR_RTN_B32";
        case 44:  return "DS_MSKOR_RTN_B32";
        case 45:  return "DS_WRXCHG_RTN_B32";
        case 48:  return "DS_CMPST_RTN_B32";
        case 50:  return "DS_MIN_RTN_F32";
        case 51:  return "DS_MAX_RTN_F32";
        case 53:  return "DS_SWIZZLE_B32";
        case 54:  return "DS_READ_B32";
        case 55:  return "DS_READ2_B32";
        case 56:  return "DS_READ2ST64_B32";
        case 57:  return "DS_READ_I8";
        case 58:  return "DS_READ_U8";
        case 59:  return "DS_READ_I16";
        case 60:  return "DS_READ_U16";
        case 61:  return "DS_CONSUME";
        case 62:  return "DS_APPEND";
        case 63:  return "DS_ORDERED_COUNT";
        case 64:  return "DS_ADD_U64";
        case 77:  return "DS_WRITE_B64";
        case 78:  return "DS_WRITE2_B64";
        case 79:  return "DS_WRITE2ST64_B64";
        case 85:  return "DS_ADD_RTN_F32";
        case 118: return "DS_READ_B64";
        case 119: return "DS_READ2_B64";
        case 120: return "DS_READ2ST64_B64";
        case 160: return "DS_WRITE_B8_D16_HI";
        case 161: return "DS_WRITE_B16_D16_HI";
        case 162: return "DS_READ_U8_D16";
        case 163: return "DS_READ_U8_D16_HI";
        case 164: return "DS_READ_I8_D16";
        case 165: return "DS_READ_I8_D16_HI";
        case 166: return "DS_READ_U16_D16";
        case 167: return "DS_READ_U16_D16_HI";
        case 176: return "DS_WRITE_ADDTID_B32";
        case 177: return "DS_READ_ADDTID_B32";
        case 178: return "DS_PERMUTE_B32";
        case 179: return "DS_BPERMUTE_B32";
        case 222: return "DS_WRITE_B96";
        case 223: return "DS_WRITE_B128";
        case 254: return "DS_READ_B96";
        case 255: return "DS_READ_B128";
        default:  return nullptr;
    }
}

const char* lookup_flat(uint32_t op) {
    // Pure GFX10 / RDNA2 FLAT/GLOBAL/SCRATCH table (op = (w0 >> 18) & 0x7F)
    switch (op) {
        case 8:  return "FLAT_LOAD_UBYTE";
        case 9:  return "FLAT_LOAD_SBYTE";
        case 10: return "FLAT_LOAD_USHORT";
        case 11: return "FLAT_LOAD_SSHORT";
        case 12: return "FLAT_LOAD_DWORD";
        case 13: return "FLAT_LOAD_DWORDX2";
        case 14: return "FLAT_LOAD_DWORDX4";
        case 15: return "FLAT_LOAD_DWORDX3";
        case 22: return "GLOBAL_LOAD_DWORD_ADDTID";
        case 23: return "GLOBAL_STORE_DWORD_ADDTID";
        case 24: return "FLAT_STORE_BYTE";
        case 25: return "FLAT_STORE_BYTE_D16_HI";
        case 26: return "FLAT_STORE_SHORT";
        case 27: return "FLAT_STORE_SHORT_D16_HI";
        case 28: return "FLAT_STORE_DWORD";
        case 29: return "FLAT_STORE_DWORDX2";
        case 30: return "FLAT_STORE_DWORDX4";
        case 31: return "FLAT_STORE_DWORDX3";
        case 32: return "FLAT_LOAD_UBYTE_D16";
        case 33: return "FLAT_LOAD_UBYTE_D16_HI";
        case 34: return "FLAT_LOAD_SBYTE_D16";
        case 35: return "FLAT_LOAD_SBYTE_D16_HI";
        case 36: return "FLAT_LOAD_SHORT_D16";
        case 37: return "FLAT_LOAD_SHORT_D16_HI";
        case 48: return "FLAT_ATOMIC_SWAP";
        case 49: return "FLAT_ATOMIC_CMPSWAP";
        case 50: return "FLAT_ATOMIC_ADD";
        case 51: return "FLAT_ATOMIC_SUB";
        case 52: return "GLOBAL_ATOMIC_CSUB";
        case 53: return "FLAT_ATOMIC_SMIN";
        case 54: return "FLAT_ATOMIC_UMIN";
        case 55: return "FLAT_ATOMIC_SMAX";
        case 56: return "FLAT_ATOMIC_UMAX";
        case 57: return "FLAT_ATOMIC_AND";
        case 58: return "FLAT_ATOMIC_OR";
        case 59: return "FLAT_ATOMIC_XOR";
        case 60: return "FLAT_ATOMIC_INC";
        case 61: return "FLAT_ATOMIC_DEC";
        case 62: return "FLAT_ATOMIC_FCMPSWAP";
        case 63: return "FLAT_ATOMIC_FMIN";
        case 64: return "FLAT_ATOMIC_FMAX";
        case 80: return "FLAT_ATOMIC_SWAP_X2";
        case 81: return "FLAT_ATOMIC_CMPSWAP_X2";
        case 82: return "FLAT_ATOMIC_ADD_X2";
        case 83: return "FLAT_ATOMIC_SUB_X2";
        case 85: return "FLAT_ATOMIC_SMIN_X2";
        case 86: return "FLAT_ATOMIC_UMIN_X2";
        case 87: return "FLAT_ATOMIC_SMAX_X2";
        case 88: return "FLAT_ATOMIC_UMAX_X2";
        case 89: return "FLAT_ATOMIC_AND_X2";
        case 90: return "FLAT_ATOMIC_OR_X2";
        case 91: return "FLAT_ATOMIC_XOR_X2";
        case 92: return "FLAT_ATOMIC_INC_X2";
        case 93: return "FLAT_ATOMIC_DEC_X2";
        default: return nullptr;
    }
}

} // namespace

bool decode_rdna2_shader(const XboxShaderStageInfo& stage_info, Rdna2DecodedProgram& out) {
    out = Rdna2DecodedProgram{};
    out.stage = stage_info.stage;
    out.code_bytes = static_cast<uint32_t>(stage_info.code_size);
    out.fetch_attrs = stage_info.fetch_attrs;
    if (!stage_info.code_ptr || stage_info.code_size < 4) return false;

    const auto* code = static_cast<const uint8_t*>(stage_info.code_ptr);
    const uint32_t nwords = static_cast<uint32_t>(stage_info.code_size / 4u);
    out.prologue_bytes = stage_info.prologue_bytes;

    uint32_t i = out.prologue_bytes / 4u;
    while (i < nwords) {
        const uint32_t w0 = read_u32(code + i * 4u);
        const uint32_t w1 = (i + 1u < nwords) ? read_u32(code + (i + 1u) * 4u) : 0u;
        const uint32_t w2 = (i + 2u < nwords) ? read_u32(code + (i + 2u) * 4u) : 0u;
        const uint32_t w3 = (i + 3u < nwords) ? read_u32(code + (i + 3u) * 4u) : 0u;
        const uint32_t w4 = (i + 4u < nwords) ? read_u32(code + (i + 4u) * 4u) : 0u;

        Rdna2Instruction inst{};
        inst.offset_bytes = i * 4u;
        inst.raw_words[0] = w0;
        inst.dword_count  = 1;

        const uint32_t top4 = (w0 >> 28) & 0xFu;
        const uint32_t top6 = (w0 >> 26) & 0x3Fu;
        const uint32_t top7 = (w0 >> 25) & 0x7Fu;
        const uint32_t top9 = (w0 >> 23) & 0x1FFu;

        if (top9 == 0x17Fu) { // SOPP (0xBF80..0xBFFF)
            inst.encoding = Rdna2Encoding::SOPP;
            inst.opcode   = (w0 >> 16) & 0x7Fu;
            inst.extra0   = w0 & 0xFFFFu;
            if (const char* m = lookup_sopp(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
            if (inst.opcode == 16u && (inst.extra0 & 0xFu) == 9u) { // S_SENDMSG(MSG_GS_ALLOC_REQ)
                out.has_gs_alloc_req = true;
            }
            if (inst.opcode == 1u) { // S_ENDPGM
                out.hit_endpgm = true;
                out.instructions.push_back(inst);
                break;
            }
        } else if (top9 == 0x17Du) { // SOP1 (0xBE80..0xBEFF)
            inst.encoding = Rdna2Encoding::SOP1;
            inst.opcode   = (w0 >> 8) & 0xFFu;
            const uint32_t ssrc0 = w0 & 0xFFu;
            const uint32_t sdst  = (w0 >> 16) & 0x7Fu;
            if (ssrc0 == 255u) inst.dword_count = 2;
            inst.dst = make_sgpr(sdst, out.max_sgpr);
            inst.src[0] = decode_scalar_or_vgpr_9bit(ssrc0, w1, out.max_sgpr, out.max_vgpr);
            inst.src_count = 1;
            if (const char* m = lookup_sop1(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top9 == 0x17Eu) { // SOPC (0xBF00..0xBF7F)
            inst.encoding = Rdna2Encoding::SOPC;
            inst.opcode   = (w0 >> 16) & 0x7Fu;
            const uint32_t s0 = w0 & 0xFFu;
            const uint32_t s1 = (w0 >> 8) & 0xFFu;
            if (s0 == 255u || s1 == 255u) inst.dword_count = 2;
            inst.src[0] = decode_scalar_or_vgpr_9bit(s0, w1, out.max_sgpr, out.max_vgpr);
            inst.src[1] = decode_scalar_or_vgpr_9bit(s1, w1, out.max_sgpr, out.max_vgpr);
            inst.src_count = 2;
            if (const char* m = lookup_sopc(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top4 == 0xBu) { // SOPK (0xB000..0xBFFF)
            inst.encoding = Rdna2Encoding::SOPK;
            inst.opcode   = (w0 >> 23) & 0x1Fu;
            const uint32_t sdst = (w0 >> 16) & 0x7Fu;
            inst.extra0   = w0 & 0xFFFFu;
            if (inst.opcode == 21u) inst.dword_count = 2; // S_SETREG_IMM32_B32
            inst.dst = make_sgpr(sdst, out.max_sgpr);
            if (const char* m = lookup_sopk(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (((w0 >> 30) & 0x3u) == 2u) { // SOP2
            inst.encoding = Rdna2Encoding::SOP2;
            inst.opcode   = (w0 >> 23) & 0x7Fu;
            const uint32_t s0   = w0 & 0xFFu;
            const uint32_t s1   = (w0 >> 8) & 0xFFu;
            const uint32_t sdst = (w0 >> 16) & 0x7Fu;
            if (s0 == 255u || s1 == 255u) inst.dword_count = 2;
            inst.dst    = make_sgpr(sdst, out.max_sgpr);
            inst.src[0] = decode_scalar_or_vgpr_9bit(s0, w1, out.max_sgpr, out.max_vgpr);
            inst.src[1] = decode_scalar_or_vgpr_9bit(s1, w1, out.max_sgpr, out.max_vgpr);
            inst.src_count = 2;
            if (const char* m = lookup_sop2(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top7 == 0x3Fu) { // VOP1 (check BEFORE VOP2)
            inst.encoding = Rdna2Encoding::VOP1;
            inst.opcode   = (w0 >> 9) & 0xFFu;
            const uint32_t s0   = w0 & 0x1FFu;
            const uint32_t vdst = (w0 >> 17) & 0xFFu;
            if (inst.opcode == 2u) { // V_READFIRSTLANE_B32 writes to SGPR
                inst.dst = make_sgpr(vdst & 0x7Fu, out.max_sgpr);
            } else {
                inst.dst = make_vgpr(vdst, out.max_vgpr);
            }
            if (s0 == 0xF9u) { // SDWA (2 dwords)
                inst.dword_count = 2;
                const bool s0_scalar = ((w1 >> 23) & 1u) != 0;
                inst.src[0] = s0_scalar
                    ? decode_scalar_or_vgpr_9bit(w1 & 0xFFu, 0, out.max_sgpr, out.max_vgpr)
                    : make_vgpr(w1 & 0xFFu, out.max_vgpr);
                inst.extra0 = 1u;
                inst.extra1 = w1;
                inst.is_sdwa = true;
            } else if (s0 == 0xFAu || s0 == 0xE9u || s0 == 0xEAu) { // DPP16/DPP8 (2 dwords)
                inst.dword_count = 2;
                inst.src[0] = make_vgpr(w1 & 0xFFu, out.max_vgpr);
                inst.extra0 = (s0 == 0xFAu) ? 2u : ((s0 == 0xE9u) ? 3u : 4u);
                inst.extra1 = w1;
            } else {
                if (s0 == 255u) inst.dword_count = 2;
                inst.src[0] = decode_scalar_or_vgpr_9bit(s0, w1, out.max_sgpr, out.max_vgpr);
            }
            inst.src_count = 1;
            if (const char* m = lookup_vop1(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top7 == 0x3Eu) { // VOPC (check BEFORE VOP2)
            inst.encoding = Rdna2Encoding::VOPC;
            inst.opcode   = (w0 >> 17) & 0xFFu;
            const uint32_t s0 = w0 & 0x1FFu;
            const uint32_t v1 = (w0 >> 9) & 0xFFu;
            if (s0 == 0xF9u) {
                inst.dword_count = 2;
                const bool s0_scalar = ((w1 >> 23) & 1u) != 0;
                const bool s1_scalar = ((w1 >> 31) & 1u) != 0;
                inst.src[0] = s0_scalar
                    ? decode_scalar_or_vgpr_9bit(w1 & 0xFFu, 0, out.max_sgpr, out.max_vgpr)
                    : make_vgpr(w1 & 0xFFu, out.max_vgpr);
                inst.src[1] = s1_scalar
                    ? decode_scalar_or_vgpr_9bit(v1, 0, out.max_sgpr, out.max_vgpr)
                    : make_vgpr(v1, out.max_vgpr);
                inst.extra0 = 1u;
                inst.extra1 = w1;
                inst.is_sdwa = true;
                if (((w1 >> 15) & 1u) != 0u) { // SD=1: explicit scalar dst (SDST = w1[14:8])
                    const uint32_t sdst = (w1 >> 8) & 0x7Fu;
                    inst.dst = make_sgpr(sdst, out.max_sgpr);
                }
            } else if (s0 == 0xFAu || s0 == 0xE9u || s0 == 0xEAu) {
                inst.dword_count = 2;
                inst.src[0] = make_vgpr(w1 & 0xFFu, out.max_vgpr);
                inst.src[1] = make_vgpr(v1, out.max_vgpr);
                inst.extra0 = (s0 == 0xFAu) ? 2u : ((s0 == 0xE9u) ? 3u : 4u);
                inst.extra1 = w1;
            } else {
                if (s0 == 255u) inst.dword_count = 2;
                inst.src[0] = decode_scalar_or_vgpr_9bit(s0, w1, out.max_sgpr, out.max_vgpr);
                inst.src[1] = make_vgpr(v1, out.max_vgpr);
            }
            inst.src_count = 2;
            inst.mnemonic  = lookup_vopc(inst.opcode);
            inst.known     = (inst.mnemonic != nullptr);
        } else if (((w0 >> 31) & 1u) == 0u) { // VOP2
            inst.encoding = Rdna2Encoding::VOP2;
            inst.opcode   = (w0 >> 25) & 0x3Fu;
            const uint32_t s0   = w0 & 0x1FFu;
            const uint32_t v1   = (w0 >> 9) & 0xFFu;
            const uint32_t vdst = (w0 >> 17) & 0xFFu;
            inst.dst = make_vgpr(vdst, out.max_vgpr);
            if (s0 == 0xF9u) { // SDWA (2 dwords)
                inst.dword_count = 2;
                const bool s0_scalar = ((w1 >> 23) & 1u) != 0;
                const bool s1_scalar = ((w1 >> 31) & 1u) != 0;
                inst.src[0] = s0_scalar
                    ? decode_scalar_or_vgpr_9bit(w1 & 0xFFu, 0, out.max_sgpr, out.max_vgpr)
                    : make_vgpr(w1 & 0xFFu, out.max_vgpr);
                inst.src[1] = s1_scalar
                    ? decode_scalar_or_vgpr_9bit(v1, 0, out.max_sgpr, out.max_vgpr)
                    : make_vgpr(v1, out.max_vgpr);
                inst.extra0 = 1u;
                inst.extra1 = w1;
                inst.is_sdwa = true;
            } else if (s0 == 0xFAu || s0 == 0xE9u || s0 == 0xEAu) { // DPP16/DPP8 (2 dwords)
                inst.dword_count = 2;
                inst.src[0] = make_vgpr(w1 & 0xFFu, out.max_vgpr);
                inst.src[1] = make_vgpr(v1, out.max_vgpr);
                inst.extra0 = (s0 == 0xFAu) ? 2u : ((s0 == 0xE9u) ? 3u : 4u);
                inst.extra1 = w1;
            } else {
                if (s0 == 255u ||
                    inst.opcode == 32u || inst.opcode == 33u ||
                    inst.opcode == 44u || inst.opcode == 45u ||
                    inst.opcode == 55u || inst.opcode == 56u) {
                    inst.dword_count = 2;
                }
                inst.src[0] = decode_scalar_or_vgpr_9bit(s0, w1, out.max_sgpr, out.max_vgpr);
                inst.src[1] = make_vgpr(v1, out.max_vgpr);
            }
            inst.src_count = 2;
            if (const char* m = lookup_vop2(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x3Du) { // SMEM (0xF4..0xF7)
            inst.encoding    = Rdna2Encoding::SMEM;
            inst.dword_count = 2;
            inst.opcode      = (w0 >> 18) & 0xFFu;
            const uint32_t sbase  = (w0 & 0x3Fu) * 2u;
            const uint32_t sdata  = (w0 >> 6) & 0x7Fu;
            const uint32_t offset = w1 & 0x1FFFFFu;
            const uint32_t soff   = (w1 >> 25) & 0x7Fu;
            inst.dst       = make_sgpr(sdata, out.max_sgpr);
            inst.src[0]    = make_sgpr(sbase, out.max_sgpr);
            if (soff != 125u) { // 125 (0x7D) = SGPR_NULL in GFX10/RDNA2
                inst.src[1]    = make_sgpr(soff, out.max_sgpr);
                inst.src_count = 2;
            } else {
                inst.src_count = 1;
            }
            inst.extra0    = offset;
            inst.extra1    = sbase;
            ++out.smem_loads;
            if (const char* m = lookup_smem(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x3Eu) { // EXP (0xF8..0xFB)
            inst.encoding    = Rdna2Encoding::EXP;
            inst.dword_count = 2;
            const uint32_t en     = w0 & 0xFu;
            const uint32_t target = (w0 >> 4) & 0x3Fu;
            inst.opcode   = target;
            inst.extra0   = en;
            inst.extra1   = (w0 >> 10) & 0x7u; // compr (bit0), done (bit1), vm (bit2)
            for (int c = 0; c < 4; ++c) {
                const uint32_t vr = (w1 >> (c * 8)) & 0xFFu;
                inst.src[c] = make_vgpr(vr, out.max_vgpr);
            }
            inst.src_count = 4;
            inst.known     = true;
            if (target <= 7u) {
                inst.mnemonic = "EXP_MRT";
                out.mrt_export_mask |= (1u << target);
            } else if (target == 8u) {
                inst.mnemonic = "EXP_MRZ";
            } else if (target == 12u) {
                inst.mnemonic = "EXP_POS0";
                out.exports_pos0 = true;
            } else if (target == 13u) {
                inst.mnemonic = "EXP_POS1";
            } else if (target == 14u) {
                inst.mnemonic = "EXP_POS2";
            } else if (target == 15u) {
                inst.mnemonic = "EXP_POS3";
            } else if (target == 20u) {
                inst.mnemonic = "EXP_PRIM";
                out.exports_prim = true;
            } else if (target >= 32u && target < 64u) {
                inst.mnemonic = "EXP_PARAM";
                out.param_export_mask |= (1u << (target - 32u));
            } else {
                inst.mnemonic = "EXP_OTHER";
            }
        } else if (top6 == 0x35u) { // VOP3 (0xD4..0xD7)
            inst.encoding    = Rdna2Encoding::VOP3;
            inst.dword_count = 2;
            inst.opcode      = (w0 >> 16) & 0x3FFu;
            const uint32_t vdst = w0 & 0xFFu;
            const uint32_t s0   = w1 & 0x1FFu;
            const uint32_t s1   = (w1 >> 9) & 0x1FFu;
            const uint32_t s2   = (w1 >> 18) & 0x1FFu;
            if ((inst.opcode != 864u && s0 == 255u) || s1 == 255u || s2 == 255u) {
                inst.dword_count = 3;
            }
            if (inst.opcode < 256u || inst.opcode == 864u || inst.opcode == 386u) {
                inst.dst = make_sgpr(vdst & 0x7Fu, out.max_sgpr);
            } else {
                inst.dst = make_vgpr(vdst, out.max_vgpr);
            }
            if (inst.opcode == 864u) {
                inst.src[0] = make_vgpr(s0 & 0xFFu, out.max_vgpr);
            } else {
                inst.src[0] = decode_scalar_or_vgpr_9bit(s0, w2, out.max_sgpr, out.max_vgpr);
            }
            inst.src[1]    = decode_scalar_or_vgpr_9bit(s1, w2, out.max_sgpr, out.max_vgpr);
            inst.src[2]    = decode_scalar_or_vgpr_9bit(s2, w2, out.max_sgpr, out.max_vgpr);
            inst.src_count = 3;
            inst.extra0    = (w0 >> 8) & 0xFFu;   // [2:0]=abs (or [6:0]=sdst for VOP3b), bit7=clamp
            inst.extra1    = (w1 >> 27) & 0x1Fu;  // [1:0]=omod, [4:2]=neg
            if (inst.opcode == 296u || inst.opcode == 297u || inst.opcode == 298u ||
                inst.opcode == 783u || inst.opcode == 784u || inst.opcode == 793u ||
                inst.opcode == 365u || inst.opcode == 366u) {
                const uint32_t sdst = inst.extra0 & 0x7Fu;
                if (sdst < 106u && sdst > out.max_sgpr) {
                    out.max_sgpr = sdst;
                }
            }
            if (const char* m = lookup_vop3(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x33u) { // VOP3P (0xCC..0xCF)
            inst.encoding    = Rdna2Encoding::VOP3P;
            inst.dword_count = 2;
            inst.opcode      = (w0 >> 16) & 0x7Fu;
            const uint32_t vdst = w0 & 0xFFu;
            const uint32_t s0   = w1 & 0x1FFu;
            const uint32_t s1   = (w1 >> 9) & 0x1FFu;
            const uint32_t s2   = (w1 >> 18) & 0x1FFu;
            if (s0 == 255u || s1 == 255u || s2 == 255u) {
                inst.dword_count = 3;
            }
            inst.dst       = make_vgpr(vdst, out.max_vgpr);
            inst.src[0]    = decode_scalar_or_vgpr_9bit(s0, w2, out.max_sgpr, out.max_vgpr);
            inst.src[1]    = decode_scalar_or_vgpr_9bit(s1, w2, out.max_sgpr, out.max_vgpr);
            inst.src[2]    = decode_scalar_or_vgpr_9bit(s2, w2, out.max_sgpr, out.max_vgpr);
            inst.src_count = 3;
            const uint32_t neg_hi    = (w0 >> 8)  & 0x7u;
            const uint32_t op_sel    = (w0 >> 11) & 0x7u;
            const uint32_t op_sel_hi = ((w1 >> 27) & 0x3u) | (((w0 >> 14) & 0x1u) << 2u);
            const uint32_t clamp_bit = (w0 >> 15) & 0x1u;
            const uint32_t neg_lo    = (w1 >> 29) & 0x7u;
            inst.extra0    = neg_hi | (op_sel << 3) | (clamp_bit << 7);
            inst.extra1    = op_sel_hi | (neg_lo << 3);
            if (const char* m = lookup_vop3p(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x32u) { // VINTRP (0xC8..0xCB)
            inst.encoding    = Rdna2Encoding::VINTRP;
            inst.dword_count = 1;
            inst.opcode      = (w0 >> 16) & 0x3u;
            const uint32_t vsrc = w0 & 0xFFu;
            const uint32_t chan = (w0 >> 8) & 0x3u;
            const uint32_t attr = (w0 >> 10) & 0x3Fu;
            const uint32_t vdst = (w0 >> 18) & 0xFFu;
            inst.dst       = make_vgpr(vdst, out.max_vgpr);
            inst.src[0]    = make_vgpr(vsrc, out.max_vgpr);
            inst.src_count = 1;
            inst.extra0    = attr;
            inst.extra1    = chan;
            inst.known     = (inst.opcode <= 2u);
            switch (inst.opcode) {
                case 0: inst.mnemonic = "V_INTERP_P1_F32"; break;
                case 1: inst.mnemonic = "V_INTERP_P2_F32"; break;
                case 2: inst.mnemonic = "V_INTERP_MOV_F32"; break;
                default: break;
            }
        } else if (top6 == 0x38u) { // MUBUF (0xE0..0xE3)
            inst.encoding    = Rdna2Encoding::MUBUF;
            inst.dword_count = 2;
            inst.opcode      = (w0 >> 18) & 0xFFu; // GFX10 MUBUF OP ocupa 8 bits w0[25:18] (op 128..135 = FORMAT_D16_*)
            const uint32_t vaddr = w1 & 0xFFu;
            const uint32_t vdata = (w1 >> 8) & 0xFFu;
            const uint32_t srsrc = ((w1 >> 16) & 0x1Fu) * 4u;
            const uint32_t soff  = (w1 >> 24) & 0xFFu;
            inst.dst       = make_vgpr(vdata, out.max_vgpr);
            inst.src[0]    = make_vgpr(vaddr, out.max_vgpr);
            inst.src[1]    = make_sgpr(srsrc, out.max_sgpr);
            inst.src[2]    = decode_scalar_or_vgpr_9bit(soff, 0u, out.max_sgpr, out.max_vgpr);
            inst.src_count = 3;
            inst.extra0    = w0 & 0xFFFu;           // 12-bit byte offset
            inst.extra1    = ((w0 >> 12) & 0x3u) | (((w0 >> 14) & 0x1u) << 2u); // bit0=offen, bit1=idxen, bit2=glc
            ++out.vbuf_loads;
            if (const char* m = lookup_mubuf(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x3Au) { // MTBUF (0xE8..0xEB)
            inst.encoding    = Rdna2Encoding::MTBUF;
            inst.dword_count = 2;
            inst.opcode      = ((w0 >> 16) & 0x7u) | (((w1 >> 23) & 0x1u) << 3);
            const uint32_t vaddr = w1 & 0xFFu;
            const uint32_t vdata = (w1 >> 8) & 0xFFu;
            const uint32_t srsrc = ((w1 >> 16) & 0x1Fu) * 4u;
            const uint32_t soff  = (w1 >> 24) & 0xFFu;
            inst.dst       = make_vgpr(vdata, out.max_vgpr);
            inst.src[0]    = make_vgpr(vaddr, out.max_vgpr);
            inst.src[1]    = make_sgpr(srsrc, out.max_sgpr);
            inst.src[2]    = decode_scalar_or_vgpr_9bit(soff, 0u, out.max_sgpr, out.max_vgpr);
            inst.src_count = 3;
            inst.extra0    = w0 & 0xFFFu;           // 12-bit byte offset
            inst.extra1    = ((w0 >> 12) & 0x3u) | (((w0 >> 19) & 0x7Fu) << 8); // [1:0]=offen/idxen, [14:8]=GFX10 format
            ++out.vbuf_loads;
            if (const char* m = lookup_mtbuf(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x3Cu) { // MIMG (0xF0..0xF3)
            inst.encoding    = Rdna2Encoding::MIMG;
            const uint32_t nsa_extra = (w0 >> 1) & 0x3u;
            inst.dword_count = 2u + nsa_extra;
            // Pure GFX10 MIMGe_gfx10: op[6:0]=w0[24:18], op[7]=w0[0] (bit25 is SLC!)
            inst.opcode      = ((w0 >> 18) & 0x7Fu) | ((w0 & 1u) << 7u);
            const uint32_t dmask = (w0 >> 8) & 0xFu;
            const uint32_t vaddr = w1 & 0xFFu;
            const uint32_t vdata = (w1 >> 8) & 0xFFu;
            const uint32_t srsrc = ((w1 >> 16) & 0x1Fu) * 4u;
            const uint32_t ssamp = ((w1 >> 21) & 0x1Fu) * 4u;
            inst.dst       = make_vgpr(vdata, out.max_vgpr);
            inst.src[0]    = make_vgpr(vaddr, out.max_vgpr);
            inst.src[1]    = make_sgpr(srsrc, out.max_sgpr);
            inst.src[2]    = make_sgpr(ssamp, out.max_sgpr);
            inst.src_count = 3;
            inst.extra0    = dmask;
            // GFX10 MIMG: w0[5:3]=dim, w0[12]=unorm, w0[15]=r128, w1[30]=a16, w1[31]=d16
            const uint32_t mimg_dim = (w0 >> 3) & 0x7u;
            inst.extra1    = mimg_dim
                           | (((w0 >> 12) & 0x1u) << 8)
                           | (((w1 >> 31) & 0x1u) << 9)
                           | (((w1 >> 30) & 0x1u) << 10); // [2:0]=dim, bit8=unorm, bit9=d16, bit10=a16, [23:16]=nsa_vaddr2, bit24=has_nsa_vaddr2
            if (nsa_extra >= 1u) {
                const uint32_t nw[3] = {w2, w3, w4};
                for (uint32_t k = 0; k < nsa_extra; ++k) {
                    for (uint32_t b = 0; b < 4u; ++b) {
                        uint32_t vr = (nw[k] >> (b * 8u)) & 0xFFu;
                        if (vr > out.max_vgpr) out.max_vgpr = vr;
                    }
                }
                // NSA address word 0 low byte is 2nd coord VGPR (V), byte 1 is 3rd coord VGPR (W/Slice)
                inst.src[3] = make_vgpr(w2 & 0xFFu, out.max_vgpr);
                inst.src_count = 4;
                const uint32_t nsa_vaddr2 = (w2 >> 8) & 0xFFu;
                inst.extra1 |= (nsa_vaddr2 << 16u) | (1u << 24u);
            } else if (mimg_dim == 2u || mimg_dim == 5u || mimg_dim == 3u) {
                // Non-NSA 3D / 2D_ARRAY / CUBE uses sequential vaddr+1 and vaddr+2
                if (vaddr + 2u > out.max_vgpr) out.max_vgpr = vaddr + 2u;
            }
            ++out.image_samples;
            if (const char* m = lookup_mimg(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            }
        } else if (top6 == 0x36u) { // LDS / DS (0xD8..0xDB)
            inst.encoding    = Rdna2Encoding::LDS;
            inst.dword_count = 2;
            inst.opcode      = (w0 >> 18) & 0xFFu;
            const uint32_t addr  = w1 & 0xFFu;
            const uint32_t data0 = (w1 >> 8) & 0xFFu;
            const uint32_t data1 = (w1 >> 16) & 0xFFu;
            const uint32_t vdst  = (w1 >> 24) & 0xFFu;
            inst.dst       = make_vgpr(vdst, out.max_vgpr);
            inst.src[0]    = make_vgpr(addr, out.max_vgpr);
            inst.src[1]    = make_vgpr(data0, out.max_vgpr);
            inst.src[2]    = make_vgpr(data1, out.max_vgpr);
            inst.src_count = 3;
            inst.extra0    = w0 & 0xFFu;          // offset0
            inst.extra1    = (w0 >> 8) & 0xFFu;   // offset1
            if (const char* m = lookup_ds(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            } else {
                inst.mnemonic = "DS_OP";
            }
        } else if (top6 == 0x37u) { // FLAT/GLOBAL/SCRATCH (0xDC..0xDF)
            inst.encoding    = Rdna2Encoding::FLAT;
            inst.dword_count = 2;
            inst.opcode      = (w0 >> 18) & 0x7Fu;
            const uint32_t vaddr = w1 & 0xFFu;
            const uint32_t vdata = (w1 >> 8) & 0xFFu;
            const uint32_t saddr = (w1 >> 16) & 0x7Fu;
            const uint32_t vdst  = (w1 >> 24) & 0xFFu;
            inst.dst       = make_vgpr(vdst, out.max_vgpr);
            inst.src[0]    = make_vgpr(vaddr, out.max_vgpr);
            inst.src[1]    = make_vgpr(vdata, out.max_vgpr);
            inst.src[2]    = make_sgpr(saddr, out.max_sgpr);
            inst.src_count = 3;
            inst.extra0    = w0 & 0xFFFu;         // 12-bit offset
            inst.extra1    = (w0 >> 14) & 0x3u;   // seg: 0=FLAT, 1=SCRATCH, 2=GLOBAL
            if (const char* m = lookup_flat(inst.opcode)) {
                inst.mnemonic = m;
                inst.known    = true;
            } else {
                inst.mnemonic = "FLAT_OP";
            }
        }

        if (inst.dword_count >= 2u) inst.raw_words[1] = w1;
        if (inst.dword_count >= 3u) inst.raw_words[2] = w2;
        if (inst.dword_count >= 4u) inst.raw_words[3] = w3;
        if (inst.dword_count >= 5u) inst.raw_words[4] = w4;
        if (!inst.known) {
            ++out.unknown_opcodes;
        }
        out.instructions.push_back(inst);
        i += inst.dword_count;
    }

    return !out.instructions.empty();
}

static std::string format_operand(const Rdna2Operand& op) {
    switch (op.kind) {
        case Rdna2Operand::Kind::SGPR:      return fmt::format("s{}", op.reg);
        case Rdna2Operand::Kind::VGPR:      return fmt::format("v{}", op.reg);
        case Rdna2Operand::Kind::InlineInt: return fmt::format("{}", static_cast<int32_t>(op.literal));
        case Rdna2Operand::Kind::InlineFloat: {
            float f = 0.0f;
            std::memcpy(&f, &op.literal, 4);
            return fmt::format("{:.3g}f", f);
        }
        case Rdna2Operand::Kind::Literal32: return fmt::format("0x{:X}", op.literal);
        case Rdna2Operand::Kind::Special:   return fmt::format("spec({})", op.reg);
        default:                            return "_";
    }
}

std::string format_decoded_program(const Rdna2DecodedProgram& prog) {
    std::ostringstream os;
    os << fmt::format("Stage={} code={}B prologue={}B insts={} unknown={} endpgm={} max_s={} max_v={} "
                      "pos0={} param_mask=0x{:X} mrt_mask=0x{:X} smem={} vbuf={} mimg={}\n",
                      stage_name(prog.stage), prog.code_bytes, prog.prologue_bytes,
                      prog.instructions.size(), prog.unknown_opcodes, prog.hit_endpgm,
                      prog.max_sgpr, prog.max_vgpr, prog.exports_pos0, prog.param_export_mask,
                      prog.mrt_export_mask, prog.smem_loads, prog.vbuf_loads, prog.image_samples);
    for (const auto& inst : prog.instructions) {
        std::string ops;
        if (inst.dst.kind != Rdna2Operand::Kind::None) {
            ops += format_operand(inst.dst);
        }
        for (uint8_t s = 0; s < inst.src_count && s < 4u; ++s) {
            if (!ops.empty()) ops += ", ";
            ops += format_operand(inst.src[s]);
        }
        if (inst.extra0 != 0 || inst.extra1 != 0) {
            ops += fmt::format(" [e0=0x{:X} e1=0x{:X}]", inst.extra0, inst.extra1);
        }
        if (inst.dword_count == 1) {
            os << fmt::format("  +{:03X}: {:08X}                   {} {}\n",
                              inst.offset_bytes, inst.raw_words[0], inst.mnemonic, ops);
        } else if (inst.dword_count == 2) {
            os << fmt::format("  +{:03X}: {:08X} {:08X}          {} {}\n",
                              inst.offset_bytes, inst.raw_words[0], inst.raw_words[1], inst.mnemonic, ops);
        } else {
            os << fmt::format("  +{:03X}: {:08X} {:08X} {:08X} {} {}\n",
                              inst.offset_bytes, inst.raw_words[0], inst.raw_words[1], inst.raw_words[2], inst.mnemonic, ops);
        }
    }
    return os.str();
}

} // namespace mendoza::gpu::rdna2

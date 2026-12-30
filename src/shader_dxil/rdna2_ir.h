#pragma once
// ============================================================================
//  Mendoza | GTA VI — Typed SSA IR for RDNA2 → HLSL SM 6.6 Lifting (M3)
//  Lowers Rdna2DecodedProgram + Rdna2Cfg into typed SSA instructions while
//  preserving RDNA2 bit-exact semantics, modifiers, bindless resources, LDS,
//  and Wave32/Wave64 operations.
// ============================================================================

#include "rdna2_cfg.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace mendoza::shader {

using IrValueId = uint32_t;
inline constexpr IrValueId kInvalidIrValue = 0xFFFFFFFFu;

enum class IrType : uint8_t {
    Void = 0,
    U32,
    I32,
    F32,
    Bool,
};

enum class IrRegFile : uint8_t {
    SGPR = 0,
    VGPR,
    SCC,
    VCC,
    EXEC,
    M0,
};

enum class IrOp : uint16_t {
    Nop = 0,

    // Constants & register state
    ConstU32,
    ConstF32,
    ReadReg,     // imm0=reg_file, imm1=reg_idx
    WriteReg,    // imm0=reg_file, imm1=reg_idx, src[0]=val
    BitCastU32,
    BitCastF32,

    // Stage inputs / interpolation
    InterpP1,    // imm0=attr, imm1=chan, src[0]=vsrc
    InterpP2,    // imm0=attr, imm1=chan, src[0]=vdst_prev, src[1]=vsrc
    InterpMov,   // imm0=attr, imm1=chan

    // Integer / bitwise ALU (U32/I32)
    AddU32,
    SubU32,
    MulI32,
    MulU24,
    MulHiU32,
    MulHiI32,
    AndU32,
    OrU32,
    XorU32,
    NotU32,
    ShlU32,
    LshrU32,
    AshrI32,
    BfeU32,
    BfeI32,
    BfiU32,
    MinI32,
    MaxI32,
    MinU32,
    MaxU32,
    SelectU32,
    CountBitsU32,
    FirstBitLoU32,
    FirstBitHiU32,
    BitRevU32,

    // Integer comparisons (produces Bool)
    CmpEqU32,
    CmpNeU32,
    CmpLtI32,
    CmpLeI32,
    CmpGtI32,
    CmpGeI32,
    CmpLtU32,
    CmpLeU32,
    CmpGtU32,
    CmpGeU32,

    // Float32 ALU
    FAdd,
    FSub,
    FMul,
    FFma,
    FMin,
    FMax,
    FRcp,
    FRsq,
    FSqrt,
    FLog2,
    FExp2,
    FSin,
    FCos,
    FFloor,
    FCeil,
    FTrunc,
    FRndne,
    FFract,
    FAbs,
    FNeg,
    FSat,

    // Float comparisons (produces Bool)
    FCmpEq,
    FCmpNe,
    FCmpLt,
    FCmpLe,
    FCmpGt,
    FCmpGe,
    FCmpOrd,
    FCmpUno,

    // Conversions & 16-bit packing
    I32ToF32,
    U32ToF32,
    F32ToI32,
    F32ToU32,
    F16ToF32,
    F32ToF16,
    PackHalf2x16,
    UnpackHalfLo,
    UnpackHalfHi,

    // Wave intrinsics (SM 6.6) & Wave64 lane bitmask ops
    WaveReadFirstLane,
    WaveReadLaneAt, // src[0]=val, src[1]=lane
    WaveWriteLane,  // imm0=vdst, src[0]=val, src[1]=lane
    WaveBallot,
    MbcntLo,        // src[0]=mask_lo, src[1]=addend (uses sv_gidx & 63u, never WaveGetLaneIndex)
    MbcntHi,        // src[0]=mask_hi, src[1]=addend (uses sv_gidx & 63u, never WaveGetLaneIndex)
    ExecFromMask64, // src[0]=lo_mask (evaluates lane bit for sv_gidx & 63u)

    // Memory & Bindless Resources (SM 6.6 MendozaGuestDesc guarded)
    SmemLoad,       // imm0=sbase_sgpr, imm1=byte_offset, imm2=dword_count(1..8), dst_reg=imm3
    BufferLoad,     // imm0=srsrc_sgpr, imm1=offset, imm2=comps(1..4)|idxen<<8, imm3=vdst_base, src[0]=vaddr
    TBufferLoadFmt, // imm0=srsrc_sgpr, imm1=offset, imm2=comps|idxen<<8|d16<<9|(gfx10_fmt<<16), imm3=vdst_base, src[0]=vaddr
    BufferStore,    // imm0=srsrc_sgpr, imm1=offset, imm2=comps(1..4), src[0]=vaddr, src[1..4]=vdata
    BufferAtomic,  // imm0=srsrc_sgpr, imm1=atomic_kind, imm2=offset, imm3=vdst, src[0]=vaddr, src[1]=vdata
    ImageSample,   // imm0=srsrc_sgpr, imm1=ssamp_sgpr, imm2=dmask, imm3=vdst_base, src[0]=u, src[1]=v, src[2]=lod
    ImageLoad,     // imm0=srsrc_sgpr, imm1=dmask, imm2=vdst_base, src[0]=x, src[1]=y, src[2]=lod
    ImageStore,    // imm0=srsrc_sgpr, imm1=dmask, src[0]=x, src[1]=y, src[2..3]=data0..1
    LdsLoad,       // imm0=offset0, imm1=comps(1..2), imm2=vdst_base, src[0]=addr
    LdsStore,      // imm0=offset0, imm1=comps(1..2), src[0]=addr, src[1]=data0, src[2]=data1
    LdsAtomic,     // imm0=offset0, imm1=atomic_kind, imm2=vdst, src[0]=addr, src[1]=data
    GroupBarrier,

    // Exports & control flow
    ExportPos0,    // src[0..3]=xyzw (F32)
    ExportParam,   // imm0=param_idx, src[0..3]=xyzw (F32)
    ExportPrim,    // src[0]=packed_prim (U32)
    MeshAllocReq,  // src[0]=m0_val (U32: vert_cnt=[11:0], prim_cnt=[21:12])
    ExportMrt,     // imm0=mrt_idx, imm1=compr, src[0..3]=xyzw (F32)
    ExportDepth,   // src[0]=z (F32)
    Discard,
    EndPgm,
};

struct IrInst {
    IrValueId id   = kInvalidIrValue;
    IrOp      op   = IrOp::Nop;
    IrType    type = IrType::Void;
    IrValueId src[4]{kInvalidIrValue, kInvalidIrValue, kInvalidIrValue, kInvalidIrValue};
    uint8_t   src_count = 0;
    uint32_t  imm0 = 0;
    uint32_t  imm1 = 0;
    uint32_t  imm2 = 0;
    uint32_t  imm3 = 0;
};

struct IrBlock {
    uint32_t             id               = 0;
    int32_t              succ_fallthrough = -1;
    int32_t              succ_branch      = -1;
    CfgBranchCond        branch_cond      = CfgBranchCond::None;
    bool                 ends_with_endpgm = false;
    std::vector<IrInst>  insts;
};

struct IrProgram {
    mendoza::gpu::rdna2::ShaderStage stage = mendoza::gpu::rdna2::ShaderStage::Unknown;
    uint32_t num_sgprs         = 32;
    uint32_t num_vgprs         = 16;
    uint32_t vinterp_attr_mask = 0;
    uint32_t param_export_mask = 0;
    uint32_t mrt_export_mask   = 0;
    bool     exports_pos0      = false;
    bool     exports_prim      = false;
    bool     exports_depth     = false;
    bool     has_gs_alloc_req  = false;
    bool     uses_lds          = false;
    bool     uses_wave64       = false;
    bool     uses_discard      = false;
    bool     uses_bindless_mem  = false;
    bool     uses_images        = false;
    bool     is_mega_shader     = false;
    bool     ps_v2_pos_fixed_pt = false;
    uint32_t lifted_inst_count = 0;
    uint32_t unknown_inst_count = 0;
    uint32_t cs_threads_x      = 64;
    uint32_t cs_threads_y      = 1;
    uint32_t cs_threads_z      = 1;
    uint32_t ms_threads_x      = 64;
    uint32_t ms_max_verts      = 64;
    uint32_t ms_max_prims      = 64;
    std::vector<IrBlock> blocks;
};

/// Lifts a decoded RDNA2 program + CFG into typed SSA IR.
/// If `audit_fallbacks` is non-null, records static fallback/unknown/stub opcode frequencies.
bool build_rdna2_ir(const mendoza::gpu::rdna2::Rdna2DecodedProgram& prog,
                    const Rdna2Cfg& cfg,
                    IrProgram& out,
                    std::unordered_map<std::string, uint64_t>* audit_fallbacks = nullptr);

} // namespace mendoza::shader

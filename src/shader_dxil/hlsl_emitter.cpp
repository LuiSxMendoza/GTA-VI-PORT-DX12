// ============================================================================
//  Mendoza | GTA VI — HLSL SM 6.6 Emitter from Typed RDNA2 IR (M3)
// ============================================================================

#include "hlsl_emitter.h"
#include "dxil_compiler.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace mendoza::shader {

namespace detail {

using namespace mendoza::gpu::rdna2;

namespace {

std::string val_name(IrValueId id) {
    return "t" + std::to_string(id);
}

std::string hex_u32(uint32_t v) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "0x%08Xu", v);
    return buf;
}

} // namespace

uint32_t highest_bit_plus_one(uint32_t mask, uint32_t max_bits) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < max_bits; ++i) {
        if (mask & (1u << i)) count = i + 1u;
    }
    return count;
}

void emit_common_preamble(std::ostringstream& os, const IrProgram& ir, uint64_t hash) {
    char hbuf[32]{};
    std::snprintf(hbuf, sizeof(hbuf), "0x%016llX", static_cast<unsigned long long>(hash));
    os << "// Mendoza RDNA2 -> HLSL SM 6.6 (hash=" << hbuf
       << ", stage=" << stage_name(ir.stage)
       << ", insts=" << ir.lifted_inst_count
       << ", blocks=" << ir.blocks.size() << ")\n\n";

    // Global SM 6.6 Root Signature bindings (must match Dx12DescriptorManager)
    os << "cbuffer MendozaUserSgprs : register(b0, space0) {\n"
       << "    uint4 g_user_sgpr[8];\n"
       << "};\n";

    if (ir.uses_bindless_mem) {
        os << "cbuffer MendozaRootCbv1 : register(b1, space0) { uint4 g_cbv1[256]; };\n"
           << "ByteAddressBuffer g_root_srv : register(t0, space0);\n";
    }
    // Always bind diagnostic UAV u0 for MendozaGuestDesc validation counter.
    os << "RWByteAddressBuffer g_diag_uav : register(u0, space0);\n\n";

    if (ir.stage == ShaderStage::Compute && ir.uses_lds) {
        os << "groupshared uint g_lds[8192];\n\n";
    } else if (ir.stage == ShaderStage::Mesh && ir.uses_lds) {
        // SM 6.6 Mesh Shaders cap total groupshared memory at 28 KB.
        os << "groupshared uint g_lds[4096];\n\n";
    }

    // Hardened MendozaGuestDesc validation + strict GuestDescKind masks + safe bit/ALU helpers
    // GuestDescKind bits: Srv=1, Uav=2, Cbv=3, Sampler=4, Slot70=7, RawBuf=8, RawImg=9, ImgUav=10, Img3dSrv=11, Img2dArraySrv=12
    os << "static const uint kGuestDescMagicMask = 0xFFFFFFF0u;\n"
       << "static const uint kGuestDescMagicBase = 0x4D445340u;\n"
       << "static const uint kPackedSgprMask     = 0xFFF80000u;\n"
       << "static const uint kPackedSgprBufSrv   = 0xAD400000u;\n"
       << "static const uint kPackedSgprBufUav   = 0xAD480000u;\n"
       << "static const uint kPackedSgprSlotMask = 0x0007FFFFu;\n"
       << "static const uint kMaxSrvUavCbvSlots  = 524288u;\n"
       << "static const uint kMaxSamplerSlots    = 2048u;\n"
       << "static const uint kKindMaskBufSrv     = (1u << 3u) | (1u << 8u);\n"
       << "static const uint kKindMaskBufUav     = (1u << 2u);\n"
       << "static const uint kKindMaskImgSrv     = (1u << 1u) | (1u << 7u) | (1u << 9u);\n"
       << "static const uint kKindMaskImgUav     = (1u << 10u);\n"
       << "static const uint kKindMaskImg3dSrv   = (1u << 11u);\n"
       << "static const uint kKindMaskImg2dArrSrv = (1u << 12u);\n"
       << "static const uint kKindMaskImg1dSrv   = (1u << 13u);\n\n"
       << "uint mendoza_validate_desc(uint magic_kind, uint heap_idx, uint max_slots, uint kind_mask) {\n"
       << "    uint kind = magic_kind & 0xFu;\n"
       << "    uint ok0 = uint((magic_kind & kGuestDescMagicMask) == kGuestDescMagicBase) &\n"
       << "               ((kind_mask >> kind) & 1u) &\n"
       << "               uint(heap_idx > 0u) & uint(heap_idx < max_slots);\n"
       << "    uint pslot = magic_kind & kPackedSgprSlotMask;\n"
       << "    uint pvalid = uint(pslot > 0u) & uint(pslot < max_slots);\n"
       << "    uint ok1 = uint((magic_kind & kPackedSgprMask) == kPackedSgprBufSrv) &\n"
       << "               uint((kind_mask & kKindMaskBufSrv) != 0u) & pvalid;\n"
       << "    uint ok2 = uint((magic_kind & kPackedSgprMask) == kPackedSgprBufUav) &\n"
       << "               uint((kind_mask & kKindMaskBufUav) != 0u) & pvalid;\n"
       << "    uint res = select(ok0 != 0u, heap_idx, select((ok1 | ok2) != 0u, pslot, 0u));\n";
    if (is_desc_diag_enabled()) {
        os << "    if (res == 0u) { uint _prev = 0u; g_diag_uav.InterlockedAdd(0u, 1u, _prev); }\n";
    }
    os << "    return res;\n"
       << "}\n\n";

    os << "uint mendoza_mulhi_u32(uint a, uint b) {\n"
       << "    uint a_lo = a & 0xFFFFu, a_hi = a >> 16u;\n"
       << "    uint b_lo = b & 0xFFFFu, b_hi = b >> 16u;\n"
       << "    uint p0 = a_lo * b_lo;\n"
       << "    uint p1 = a_lo * b_hi;\n"
       << "    uint p2 = a_hi * b_lo;\n"
       << "    uint p3 = a_hi * b_hi;\n"
       << "    uint mid = (p0 >> 16u) + (p1 & 0xFFFFu) + (p2 & 0xFFFFu);\n"
       << "    return p3 + (p1 >> 16u) + (p2 >> 16u) + (mid >> 16u);\n"
       << "}\n\n"
       << "uint mendoza_bfe_u32(uint src, uint off, uint width) {\n"
       << "    uint o = off & 31u; uint w = width & 0x7Fu;\n"
       << "    uint mask = select(w >= 32u, 0xFFFFFFFFu, (1u << (w & 31u)) - 1u);\n"
       << "    return (src >> o) & mask;\n"
       << "}\n\n"
       << "uint mendoza_bfe_i32(uint src, uint off, uint width) {\n"
       << "    uint o = off & 31u; uint w = width & 0x7Fu;\n"
       << "    uint shl = (32u - o - w) & 31u; uint shr = (32u - w) & 31u;\n"
       << "    uint norm = asuint(asint(src << shl) >> shr);\n"
       << "    uint clmp = asuint(asint(src) >> o);\n"
       << "    return select(w == 0u, 0u, select((o + w) >= 32u, clmp, norm));\n"
       << "}\n\n"
       << "uint mendoza_pack_f16x2(float a, float b) {\n"
       << "    return (f32tof16(a) & 0xFFFFu) | ((f32tof16(b) & 0xFFFFu) << 16u);\n"
       << "}\n\n";

    if (ir.uses_bindless_mem) {
        os << "uint mendoza_buf_load(uint4 desc, uint byte_off) {\n"
           << "    uint slot = mendoza_validate_desc(desc.x, desc.y, kMaxSrvUavCbvSlots, kKindMaskBufSrv);\n"
           << "    if (slot == 0u) return 0u;\n"
           << "    ByteAddressBuffer buf = ResourceDescriptorHeap[NonUniformResourceIndex(slot)];\n"
           << "    return buf.Load(byte_off & ~3u);\n"
           << "}\n\n"
           << "void mendoza_buf_store(uint4 desc, uint byte_off, uint val) {\n"
           << "    uint slot = mendoza_validate_desc(desc.x, desc.y, kMaxSrvUavCbvSlots, kKindMaskBufUav);\n"
           << "    if (slot == 0u) return;\n"
           << "    RWByteAddressBuffer buf = ResourceDescriptorHeap[NonUniformResourceIndex(slot)];\n"
           << "    buf.Store(byte_off & ~3u, val);\n"
           << "}\n\n"
           << "uint mendoza_buf_atomic(uint4 desc, uint byte_off, uint val, uint kind) {\n"
           << "    uint slot = mendoza_validate_desc(desc.x, desc.y, kMaxSrvUavCbvSlots, kKindMaskBufUav);\n"
           << "    if (slot == 0u) return 0u;\n"
           << "    RWByteAddressBuffer buf = ResourceDescriptorHeap[NonUniformResourceIndex(slot)];\n"
           << "    uint prev = 0u;\n"
           << "    uint aligned = byte_off & ~3u;\n"
           << "    if (kind == 0u)      buf.InterlockedAdd(aligned, val, prev);\n"
           << "    else if (kind == 1u) buf.InterlockedMin(aligned, val, prev);\n"
           << "    else if (kind == 2u) buf.InterlockedMax(aligned, val, prev);\n"
           << "    else if (kind == 3u) buf.InterlockedAnd(aligned, val, prev);\n"
           << "    else if (kind == 4u) buf.InterlockedOr(aligned, val, prev);\n"
           << "    else if (kind == 5u) buf.InterlockedXor(aligned, val, prev);\n"
           << "    else                 buf.InterlockedExchange(aligned, val, prev);\n"
           << "    return prev;\n"
           << "}\n\n";
    }

    if (ir.uses_images) {
        os << "float4 mendoza_img_sample(uint4 tdesc, uint4 sdesc, float2 uv, float lod) {\n"
           << "    uint tslot = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImgSrv);\n"
           << "    if (tslot == 0u) return float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
           << "    uint sslot = select((uint(sdesc.x == 0x4D445344u) & uint(sdesc.y < kMaxSamplerSlots)) != 0u, sdesc.y, 0u);\n"
           << "    Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(tslot)];\n"
           << "    SamplerState samp = SamplerDescriptorHeap[NonUniformResourceIndex(sslot)];\n"
           << "    return tex.SampleLevel(samp, uv, lod);\n"
           << "}\n\n"
           << "float4 mendoza_img_sample_3d(uint4 tdesc, uint4 sdesc, float3 uvw, float lod) {\n"
           << "    uint sslot = select((uint(sdesc.x == 0x4D445344u) & uint(sdesc.y < kMaxSamplerSlots)) != 0u, sdesc.y, 0u);\n"
           << "    uint tslot3 = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImg3dSrv);\n"
           << "    if (tslot3 != 0u) {\n"
           << "        Texture3D<float4> tex3 = ResourceDescriptorHeap[NonUniformResourceIndex(tslot3)];\n"
           << "        SamplerState samp = SamplerDescriptorHeap[NonUniformResourceIndex(sslot)];\n"
           << "        return tex3.SampleLevel(samp, uvw, lod);\n"
           << "    }\n"
           << "    return mendoza_img_sample(tdesc, sdesc, uvw.xy, lod);\n"
           << "}\n\n"
           << "float4 mendoza_img_sample_2d_array(uint4 tdesc, uint4 sdesc, float3 uvs, float lod) {\n"
           << "    uint sslot = select((uint(sdesc.x == 0x4D445344u) & uint(sdesc.y < kMaxSamplerSlots)) != 0u, sdesc.y, 0u);\n"
           << "    uint tslota = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImg2dArrSrv);\n"
           << "    if (tslota != 0u) {\n"
           << "        Texture2DArray<float4> texa = ResourceDescriptorHeap[NonUniformResourceIndex(tslota)];\n"
           << "        SamplerState samp = SamplerDescriptorHeap[NonUniformResourceIndex(sslot)];\n"
           << "        return texa.SampleLevel(samp, uvs, lod);\n"
           << "    }\n"
           << "    return mendoza_img_sample(tdesc, sdesc, uvs.xy, lod);\n"
           << "}\n\n"
           << "float4 mendoza_img_sample_1d(uint4 tdesc, uint4 sdesc, float u, float lod) {\n"
           << "    uint sslot = select((uint(sdesc.x == 0x4D445344u) & uint(sdesc.y < kMaxSamplerSlots)) != 0u, sdesc.y, 0u);\n"
           << "    uint tslot1 = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImg1dSrv);\n"
           << "    if (tslot1 != 0u) {\n"
           << "        Texture1D<float4> tex1 = ResourceDescriptorHeap[NonUniformResourceIndex(tslot1)];\n"
           << "        SamplerState samp = SamplerDescriptorHeap[NonUniformResourceIndex(sslot)];\n"
           << "        return tex1.SampleLevel(samp, u, lod);\n"
           << "    }\n"
           << "    return mendoza_img_sample(tdesc, sdesc, float2(u, 0.5f), lod);\n"
           << "}\n\n"
           << "float4 mendoza_img_load(uint4 tdesc, int3 coord) {\n"
           << "    uint tslot = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImgSrv);\n"
           << "    if (tslot == 0u) return float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
           << "    Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(tslot)];\n"
           << "    return tex.Load(coord);\n"
           << "}\n\n"
           << "float4 mendoza_img_load_2d_array(uint4 tdesc, int4 coord) {\n"
           << "    uint tslota = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImg2dArrSrv);\n"
           << "    if (tslota != 0u) {\n"
           << "        Texture2DArray<float4> texa = ResourceDescriptorHeap[NonUniformResourceIndex(tslota)];\n"
           << "        return texa.Load(coord);\n"
           << "    }\n"
           << "    return mendoza_img_load(tdesc, int3(coord.x, coord.y, coord.w));\n"
           << "}\n\n"
           << "float4 mendoza_img_load_3d(uint4 tdesc, int4 coord) {\n"
           << "    uint tslot3 = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImg3dSrv);\n"
           << "    if (tslot3 != 0u) {\n"
           << "        Texture3D<float4> tex3 = ResourceDescriptorHeap[NonUniformResourceIndex(tslot3)];\n"
           << "        return tex3.Load(coord);\n"
           << "    }\n"
           << "    return mendoza_img_load(tdesc, int3(coord.x, coord.y, coord.w));\n"
           << "}\n\n"
           << "float4 mendoza_img_load_1d(uint4 tdesc, int2 coord) {\n"
           << "    uint tslot1 = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImg1dSrv);\n"
           << "    if (tslot1 != 0u) {\n"
           << "        Texture1D<float4> tex1 = ResourceDescriptorHeap[NonUniformResourceIndex(tslot1)];\n"
           << "        return tex1.Load(coord);\n"
           << "    }\n"
           << "    return mendoza_img_load(tdesc, int3(coord.x, 0, coord.y));\n"
           << "}\n\n"
           << "void mendoza_img_store(uint4 tdesc, uint2 coord, float4 val) {\n"
           << "    uint tslot = mendoza_validate_desc(tdesc.x, tdesc.y, kMaxSrvUavCbvSlots, kKindMaskImgUav);\n"
           << "    if (tslot == 0u) return;\n"
           << "    RWTexture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(tslot)];\n"
           << "    tex[coord] = val;\n"
           << "}\n\n";
    }
}

void emit_reg_read(std::ostringstream& os, IrRegFile f, uint32_t idx) {
    switch (f) {
        case IrRegFile::SGPR: os << "s[" << idx << "]"; break;
        case IrRegFile::VGPR: os << "v[" << idx << "]"; break;
        case IrRegFile::SCC:  os << "_scc"; break;
        case IrRegFile::VCC:  os << "_vcc"; break;
        case IrRegFile::EXEC: os << "_exec"; break;
        case IrRegFile::M0:   os << "_m0"; break;
    }
}

void emit_ir_inst(std::ostringstream& os, const IrInst& inst, const IrProgram& ir,
                  uint32_t max_params, uint32_t max_mrts, const char* ind) {
    const std::string dst = (inst.id != kInvalidIrValue) ? val_name(inst.id) : "";
    auto s = [&](int k) { return val_name(inst.src[k]); };
    auto sgpr_desc4 = [&](uint32_t base) {
        const uint32_t b0 = std::min(base + 0u, ir.num_sgprs - 1u);
        const uint32_t b1 = std::min(base + 1u, ir.num_sgprs - 1u);
        const uint32_t b2 = std::min(base + 2u, ir.num_sgprs - 1u);
        const uint32_t b3 = std::min(base + 3u, ir.num_sgprs - 1u);
        return "uint4(s[" + std::to_string(b0) + "], s[" + std::to_string(b1) +
               "], s[" + std::to_string(b2) + "], s[" + std::to_string(b3) + "])";
    };

    switch (inst.op) {
        case IrOp::Nop:
            break;
        case IrOp::ConstU32:
            os << ind << "uint " << dst << " = " << hex_u32(inst.imm0) << ";\n";
            break;
        case IrOp::ConstF32:
            os << ind << "float " << dst << " = asfloat(" << hex_u32(inst.imm0) << ");\n";
            break;
        case IrOp::ReadReg:
            os << ind << "uint " << dst << " = ";
            emit_reg_read(os, static_cast<IrRegFile>(inst.imm0), inst.imm1);
            os << ";\n";
            break;
        case IrOp::WriteReg:
            os << ind;
            emit_reg_read(os, static_cast<IrRegFile>(inst.imm0), inst.imm1);
            os << " = " << s(0) << ";\n";
            break;
        case IrOp::BitCastU32:
            os << ind << "uint " << dst << " = asuint(" << s(0) << ");\n";
            break;
        case IrOp::BitCastF32:
            os << ind << "float " << dst << " = asfloat(" << s(0) << ");\n";
            break;

        // Pixel interpolation
        case IrOp::InterpP1:
            os << ind << "float " << dst << " = 0.0f;\n";
            break;
        case IrOp::InterpP2:
        case IrOp::InterpMov: {
            const uint32_t attr = inst.imm0;
            const uint32_t chan = inst.imm1 & 3u;
            static constexpr char kSwiz[4] = {'x', 'y', 'z', 'w'};
            if (ir.stage == ShaderStage::Pixel && attr < max_params) {
                os << ind << "float " << dst << " = _in.p" << attr << "." << kSwiz[chan] << ";\n";
            } else {
                os << ind << "float " << dst << " = 0.0f;\n";
            }
            break;
        }

        // Integer / bitwise ALU
        case IrOp::AddU32:   os << ind << "uint " << dst << " = " << s(0) << " + " << s(1) << ";\n"; break;
        case IrOp::SubU32:   os << ind << "uint " << dst << " = " << s(0) << " - " << s(1) << ";\n"; break;
        case IrOp::MulI32:   os << ind << "uint " << dst << " = " << s(0) << " * " << s(1) << ";\n"; break;
        case IrOp::MulU24:   os << ind << "uint " << dst << " = (" << s(0) << " & 0xFFFFFFu) * (" << s(1) << " & 0xFFFFFFu);\n"; break;
        case IrOp::MulHiU32: os << ind << "uint " << dst << " = mendoza_mulhi_u32(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::MulHiI32: os << ind << "uint " << dst << " = mendoza_mulhi_u32(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::AndU32:   os << ind << "uint " << dst << " = " << s(0) << " & " << s(1) << ";\n"; break;
        case IrOp::OrU32:    os << ind << "uint " << dst << " = " << s(0) << " | " << s(1) << ";\n"; break;
        case IrOp::XorU32:   os << ind << "uint " << dst << " = " << s(0) << " ^ " << s(1) << ";\n"; break;
        case IrOp::NotU32:   os << ind << "uint " << dst << " = ~" << s(0) << ";\n"; break;
        case IrOp::ShlU32:   os << ind << "uint " << dst << " = " << s(0) << " << (" << s(1) << " & 31u);\n"; break;
        case IrOp::LshrU32:  os << ind << "uint " << dst << " = " << s(0) << " >> (" << s(1) << " & 31u);\n"; break;
        case IrOp::AshrI32:  os << ind << "uint " << dst << " = asuint(asint(" << s(0) << ") >> (" << s(1) << " & 31u));\n"; break;
        case IrOp::BfeU32:   os << ind << "uint " << dst << " = mendoza_bfe_u32(" << s(0) << ", " << s(1) << ", " << s(2) << ");\n"; break;
        case IrOp::BfeI32:   os << ind << "uint " << dst << " = mendoza_bfe_i32(" << s(0) << ", " << s(1) << ", " << s(2) << ");\n"; break;
        case IrOp::BfiU32:   os << ind << "uint " << dst << " = (" << s(0) << " & " << s(1) << ") | (~" << s(0) << " & " << s(2) << ");\n"; break;
        case IrOp::MinI32:   os << ind << "uint " << dst << " = asuint(min(asint(" << s(0) << "), asint(" << s(1) << ")));\n"; break;
        case IrOp::MaxI32:   os << ind << "uint " << dst << " = asuint(max(asint(" << s(0) << "), asint(" << s(1) << ")));\n"; break;
        case IrOp::MinU32:   os << ind << "uint " << dst << " = min(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::MaxU32:   os << ind << "uint " << dst << " = max(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::SelectU32: os << ind << "uint " << dst << " = select(" << s(0) << " != 0u, " << s(1) << ", " << s(2) << ");\n"; break;
        case IrOp::CountBitsU32:  os << ind << "uint " << dst << " = countbits(" << s(0) << ");\n"; break;
        case IrOp::FirstBitLoU32: os << ind << "uint " << dst << " = firstbitlow(" << s(0) << ");\n"; break;
        case IrOp::FirstBitHiU32: os << ind << "uint " << dst << " = firstbithigh(" << s(0) << ");\n"; break;
        case IrOp::BitRevU32:     os << ind << "uint " << dst << " = reversebits(" << s(0) << ");\n"; break;

        // Integer comparisons
        case IrOp::CmpEqU32: os << ind << "bool " << dst << " = (" << s(0) << " == " << s(1) << ");\n"; break;
        case IrOp::CmpNeU32: os << ind << "bool " << dst << " = (" << s(0) << " != " << s(1) << ");\n"; break;
        case IrOp::CmpLtI32: os << ind << "bool " << dst << " = (asint(" << s(0) << ") < asint(" << s(1) << "));\n"; break;
        case IrOp::CmpLeI32: os << ind << "bool " << dst << " = (asint(" << s(0) << ") <= asint(" << s(1) << "));\n"; break;
        case IrOp::CmpGtI32: os << ind << "bool " << dst << " = (asint(" << s(0) << ") > asint(" << s(1) << "));\n"; break;
        case IrOp::CmpGeI32: os << ind << "bool " << dst << " = (asint(" << s(0) << ") >= asint(" << s(1) << "));\n"; break;
        case IrOp::CmpLtU32: os << ind << "bool " << dst << " = (" << s(0) << " < " << s(1) << ");\n"; break;
        case IrOp::CmpLeU32: os << ind << "bool " << dst << " = (" << s(0) << " <= " << s(1) << ");\n"; break;
        case IrOp::CmpGtU32: os << ind << "bool " << dst << " = (" << s(0) << " > " << s(1) << ");\n"; break;
        case IrOp::CmpGeU32: os << ind << "bool " << dst << " = (" << s(0) << " >= " << s(1) << ");\n"; break;

        // Float32 ALU
        case IrOp::FAdd:   os << ind << "float " << dst << " = " << s(0) << " + " << s(1) << ";\n"; break;
        case IrOp::FSub:   os << ind << "float " << dst << " = " << s(0) << " - " << s(1) << ";\n"; break;
        case IrOp::FMul:   os << ind << "float " << dst << " = " << s(0) << " * " << s(1) << ";\n"; break;
        case IrOp::FFma:   os << ind << "float " << dst << " = mad(" << s(0) << ", " << s(1) << ", " << s(2) << ");\n"; break;
        case IrOp::FMin:   os << ind << "float " << dst << " = min(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::FMax:   os << ind << "float " << dst << " = max(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::FRcp:   os << ind << "float " << dst << " = rcp(" << s(0) << ");\n"; break;
        case IrOp::FRsq:   os << ind << "float " << dst << " = rsqrt(max(" << s(0) << ", 1e-30f));\n"; break;
        case IrOp::FSqrt:  os << ind << "float " << dst << " = sqrt(max(" << s(0) << ", 0.0f));\n"; break;
        case IrOp::FLog2:  os << ind << "float " << dst << " = log2(max(" << s(0) << ", 1e-30f));\n"; break;
        case IrOp::FExp2:  os << ind << "float " << dst << " = exp2(" << s(0) << ");\n"; break;
        case IrOp::FSin:   os << ind << "float " << dst << " = sin(" << s(0) << " * 6.2831853f);\n"; break;
        case IrOp::FCos:   os << ind << "float " << dst << " = cos(" << s(0) << " * 6.2831853f);\n"; break;
        case IrOp::FFloor: os << ind << "float " << dst << " = floor(" << s(0) << ");\n"; break;
        case IrOp::FCeil:  os << ind << "float " << dst << " = ceil(" << s(0) << ");\n"; break;
        case IrOp::FTrunc: os << ind << "float " << dst << " = trunc(" << s(0) << ");\n"; break;
        case IrOp::FRndne: os << ind << "float " << dst << " = round(" << s(0) << ");\n"; break;
        case IrOp::FFract: os << ind << "float " << dst << " = frac(" << s(0) << ");\n"; break;
        case IrOp::FAbs:   os << ind << "float " << dst << " = abs(" << s(0) << ");\n"; break;
        case IrOp::FNeg:   os << ind << "float " << dst << " = -(" << s(0) << ");\n"; break;
        case IrOp::FSat:   os << ind << "float " << dst << " = saturate(" << s(0) << ");\n"; break;

        // Float comparisons
        case IrOp::FCmpEq:  os << ind << "bool " << dst << " = (" << s(0) << " == " << s(1) << ");\n"; break;
        case IrOp::FCmpNe:  os << ind << "bool " << dst << " = (" << s(0) << " != " << s(1) << ");\n"; break;
        case IrOp::FCmpLt:  os << ind << "bool " << dst << " = (" << s(0) << " < " << s(1) << ");\n"; break;
        case IrOp::FCmpLe:  os << ind << "bool " << dst << " = (" << s(0) << " <= " << s(1) << ");\n"; break;
        case IrOp::FCmpGt:  os << ind << "bool " << dst << " = (" << s(0) << " > " << s(1) << ");\n"; break;
        case IrOp::FCmpGe:  os << ind << "bool " << dst << " = (" << s(0) << " >= " << s(1) << ");\n"; break;
        case IrOp::FCmpOrd: os << ind << "bool " << dst << " = (!isnan(" << s(0) << ") && !isnan(" << s(1) << "));\n"; break;
        case IrOp::FCmpUno: os << ind << "bool " << dst << " = (isnan(" << s(0) << ") || isnan(" << s(1) << "));\n"; break;

        // Conversions
        case IrOp::I32ToF32:     os << ind << "float " << dst << " = float(asint(" << s(0) << "));\n"; break;
        case IrOp::U32ToF32:     os << ind << "float " << dst << " = float(" << s(0) << ");\n"; break;
        case IrOp::F32ToI32:     os << ind << "uint " << dst << " = asuint(int(" << s(0) << "));\n"; break;
        case IrOp::F32ToU32:     os << ind << "uint " << dst << " = uint(max(" << s(0) << ", 0.0f));\n"; break;
        case IrOp::F16ToF32:     os << ind << "float " << dst << " = f16tof32(" << s(0) << " & 0xFFFFu);\n"; break;
        case IrOp::F32ToF16:     os << ind << "uint " << dst << " = f32tof16(" << s(0) << ");\n"; break;
        case IrOp::PackHalf2x16: os << ind << "uint " << dst << " = mendoza_pack_f16x2(" << s(0) << ", " << s(1) << ");\n"; break;
        case IrOp::UnpackHalfLo: os << ind << "float " << dst << " = f16tof32(" << s(0) << " & 0xFFFFu);\n"; break;
        case IrOp::UnpackHalfHi: os << ind << "float " << dst << " = f16tof32(" << s(0) << " >> 16u);\n"; break;

        // Wave ops & Wave64 lane bitmask ops (never use WaveGetLaneIndex on NVIDIA Wave32)
        case IrOp::WaveReadFirstLane:
            if (ir.stage == ShaderStage::Mesh) {
                if (ir.blocks.size() > 1u) {
                    // Multi-block Mesh lockstep: defer broadcast to uniform top-level sync loop
                    // (Candado 1: zero GroupMemoryBarrierWithGroupSync inside divergent switch/if).
                    // rdna2_cfg splits V_READFIRSTLANE_B32 into its own dedicated basic block.
                    os << ind << "if (_bcast_phase == 0u) { _bcast_val = " << s(0)
                       << "; _bcast_phase = 1u; _want_bcast = true; break; }\n"
                       << ind << "uint " << dst << " = _bcast_res;\n"
                       << ind << "_bcast_phase = 0u;\n";
                } else {
                    // Single-block Mesh: uniform barriers strictly outside any _exec branch.
                    os << ind << "uint " << dst << " = 0u;\n"
                       << ind << "{\n"
                       << ind << "    uint _w64 = (sv_gidx >> 6u) & 1u;\n"
                       << ind << "    uint _l64 = sv_gidx & 63u;\n"
                       << ind << "    if (_l64 == 0u) { _g_w64_lane[_w64] = 64u; _g_w64_bcast[_w64] = 0u; }\n"
                       << ind << "    GroupMemoryBarrierWithGroupSync();\n"
                       << ind << "    if (_exec != 0u) { InterlockedMin(_g_w64_lane[_w64], _l64); }\n"
                       << ind << "    GroupMemoryBarrierWithGroupSync();\n"
                       << ind << "    if (_exec != 0u && _l64 == _g_w64_lane[_w64]) { _g_w64_bcast[_w64] = " << s(0) << "; }\n"
                       << ind << "    GroupMemoryBarrierWithGroupSync();\n"
                       << ind << "    " << dst << " = _g_w64_bcast[_w64];\n"
                       << ind << "    GroupMemoryBarrierWithGroupSync();\n"
                       << ind << "}\n";
                }
            } else {
                os << ind << "uint " << dst << " = WaveReadLaneFirst(" << s(0) << ");\n";
            }
            break;
        case IrOp::WaveReadLaneAt:
            os << ind << "uint " << dst << " = WaveReadLaneAt(" << s(0)
               << ", min(WaveReadLaneFirst(" << s(1) << "), WaveGetLaneCount() - 1u));\n";
            break;
        case IrOp::WaveWriteLane:
            if (inst.imm0 < ir.num_vgprs) {
                os << ind << "if (WaveGetLaneIndex() == min(WaveReadLaneFirst(" << s(1)
                   << "), WaveGetLaneCount() - 1u)) { v[" << inst.imm0 << "] = " << s(0) << "; }\n";
            }
            break;
        case IrOp::WaveBallot:
            os << ind << "uint " << dst << " = WaveActiveBallot(" << s(0) << " != 0u).x;\n";
            break;
        case IrOp::MbcntLo:
            if (ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) {
                os << ind << "uint " << dst << " = countbits(" << s(0)
                   << " & select((sv_gidx & 63u) >= 32u, 0xFFFFFFFFu, (1u << (sv_gidx & 31u)) - 1u)) + "
                   << s(1) << ";\n";
            } else {
                os << ind << "uint " << dst << " = " << s(1) << ";\n";
            }
            break;
        case IrOp::MbcntHi:
            if (ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) {
                os << ind << "uint " << dst << " = countbits(" << s(0)
                   << " & select((sv_gidx & 63u) <= 32u, 0u, (1u << (((sv_gidx & 63u) - 32u) & 31u)) - 1u)) + "
                   << s(1) << ";\n";
            } else {
                os << ind << "uint " << dst << " = " << s(1) << ";\n";
            }
            break;
        case IrOp::ExecFromMask64:
            if (ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) {
                os << ind << "uint " << dst << " = select((sv_gidx & 63u) < 32u, (" << s(0)
                   << " >> (sv_gidx & 31u)) & 1u, select((" << s(0)
                   << " & 0x80000000u) != 0u, 1u, 0u));\n";
            } else {
                os << ind << "uint " << dst << " = " << s(0) << ";\n";
            }
            break;

        // Bindless Memory & Images
        case IrOp::SmemLoad: {
            const uint32_t sbase  = inst.imm0;
            const uint32_t boff   = inst.imm1;
            const uint32_t dwords = std::min(inst.imm2, 16u);
            const uint32_t sdst   = inst.imm3;
            const uint32_t count  = (sdst < ir.num_sgprs) ? std::min(dwords, ir.num_sgprs - sdst) : 0u;
            if (count == 0u) break;
            const std::string desc = sgpr_desc4(sbase);
            // Snapshot descriptor & base offset before writing s[sdst..] to avoid
            // aliasing corruption when sdst overlaps sbase..sbase+3 (common in RDNA2).
            os << ind << "{\n"
               << ind << "    uint4 _sdesc = " << desc << ";\n"
               << ind << "    uint _sbase_off = (" << s(0) << " + " << boff << "u) & ~3u;\n";
            if (count == 1u) {
                os << ind << "    s[" << sdst << "] = mendoza_buf_load(_sdesc, _sbase_off);\n";
            } else {
                os << ind << "    uint _sslot = mendoza_validate_desc(_sdesc.x, _sdesc.y, kMaxSrvUavCbvSlots, kKindMaskBufSrv);\n"
                   << ind << "    if (_sslot != 0u) {\n"
                   << ind << "        ByteAddressBuffer _sbuf = ResourceDescriptorHeap[NonUniformResourceIndex(_sslot)];\n";
                uint32_t k = 0u;
                while (k + 4u <= count) {
                    os << ind << "        uint4 _sv" << k << " = _sbuf.Load4(_sbase_off + " << (k * 4u) << "u);\n"
                       << ind << "        s[" << (sdst + k + 0u) << "] = _sv" << k << ".x; s[" << (sdst + k + 1u) << "] = _sv" << k << ".y; "
                       << "s[" << (sdst + k + 2u) << "] = _sv" << k << ".z; s[" << (sdst + k + 3u) << "] = _sv" << k << ".w;\n";
                    k += 4u;
                }
                while (k + 2u <= count) {
                    os << ind << "        uint2 _sv" << k << " = _sbuf.Load2(_sbase_off + " << (k * 4u) << "u);\n"
                       << ind << "        s[" << (sdst + k + 0u) << "] = _sv" << k << ".x; s[" << (sdst + k + 1u) << "] = _sv" << k << ".y;\n";
                    k += 2u;
                }
                while (k < count) {
                    os << ind << "        s[" << (sdst + k) << "] = _sbuf.Load(_sbase_off + " << (k * 4u) << "u);\n";
                    ++k;
                }
                os << ind << "    } else {\n";
                for (uint32_t j = 0; j < count; ++j) {
                    os << ind << "        s[" << (sdst + j) << "] = 0u;\n";
                }
                os << ind << "    }\n";
            }
            os << ind << "}\n";
            break;
        }
        case IrOp::BufferLoad: {
            const uint32_t srsrc = inst.imm0;
            const uint32_t boff  = inst.imm1;
            const bool     idxen = (inst.imm2 & 0x100u) != 0u;
            const uint32_t comps = std::min(inst.imm2 & 0xFFu, 4u);
            const uint32_t vdst  = inst.imm3;
            const uint32_t count = (vdst < ir.num_vgprs) ? std::min(comps, ir.num_vgprs - vdst) : 0u;
            if (count == 0u) break;
            const std::string desc = sgpr_desc4(srsrc);
            os << ind << "{\n"
               << ind << "    uint4 _bdesc = " << desc << ";\n";
            if (idxen) {
                os << ind << "    uint _bstride = select((_bdesc.w & 0x80000000u) != 0u, _bdesc.w & 0x3FFFu, 0u);\n"
                   << ind << "    uint _baddr = select(_bstride > 0u, (" << s(0) << ") * _bstride, " << s(0) << ")";
                if (inst.src[1] != kInvalidIrValue) {
                    os << " + (" << s(1) << ")";
                }
                os << ";\n";
            } else {
                os << ind << "    uint _baddr = " << s(0) << ";\n";
            }
            if (count == 1u) {
                if (idxen) {
                    os << ind << "    uint _boff_eff = _baddr + " << boff << "u;\n"
                       << ind << "    uint _bw = mendoza_buf_load(_bdesc, _boff_eff);\n"
                       << ind << "    if (_bstride == 2u) { v[" << vdst << "] = (_bw >> ((_boff_eff & 2u) * 8u)) & 0xFFFFu; }\n"
                       << ind << "    else if (_bstride == 1u) { v[" << vdst << "] = (_bw >> ((_boff_eff & 3u) * 8u)) & 0xFFu; }\n"
                       << ind << "    else { v[" << vdst << "] = _bw; }\n";
                } else {
                    os << ind << "    v[" << vdst << "] = mendoza_buf_load(_bdesc, _baddr + " << boff << "u);\n";
                }
            } else {
                os << ind << "    uint _bbase = (_baddr + " << boff << "u) & ~3u;\n"
                   << ind << "    uint _bslot = mendoza_validate_desc(_bdesc.x, _bdesc.y, kMaxSrvUavCbvSlots, kKindMaskBufSrv);\n"
                   << ind << "    if (_bslot != 0u) {\n"
                   << ind << "        ByteAddressBuffer _bbuf = ResourceDescriptorHeap[NonUniformResourceIndex(_bslot)];\n";
                if (count == 4u) {
                    os << ind << "        uint4 _bv = _bbuf.Load4(_bbase);\n"
                       << ind << "        v[" << (vdst + 0u) << "] = _bv.x; v[" << (vdst + 1u) << "] = _bv.y; "
                       << "v[" << (vdst + 2u) << "] = _bv.z; v[" << (vdst + 3u) << "] = _bv.w;\n";
                } else if (count == 3u) {
                    os << ind << "        uint3 _bv = _bbuf.Load3(_bbase);\n"
                       << ind << "        v[" << (vdst + 0u) << "] = _bv.x; v[" << (vdst + 1u) << "] = _bv.y; v[" << (vdst + 2u) << "] = _bv.z;\n";
                } else {
                    os << ind << "        uint2 _bv = _bbuf.Load2(_bbase);\n"
                       << ind << "        v[" << (vdst + 0u) << "] = _bv.x; v[" << (vdst + 1u) << "] = _bv.y;\n";
                }
                os << ind << "    } else {\n";
                for (uint32_t j = 0; j < count; ++j) {
                    os << ind << "        v[" << (vdst + j) << "] = 0u;\n";
                }
                os << ind << "    }\n";
            }
            os << ind << "}\n";
            break;
        }
        case IrOp::TBufferLoadFmt: {
            const uint32_t srsrc     = inst.imm0;
            const uint32_t boff      = inst.imm1;
            const bool     idxen     = (inst.imm2 & 0x100u) != 0u;
            const bool     is_d16    = (inst.imm2 & 0x200u) != 0u;
            const uint32_t comps     = std::min(inst.imm2 & 0xFFu, 4u);
            const uint32_t gfx10_fmt = (inst.imm2 >> 16u) & 0x7Fu;
            const uint32_t vdst      = inst.imm3;
            const std::string desc   = sgpr_desc4(srsrc);
            os << ind << "{\n"
               << ind << "    uint4 _bdesc = " << desc << ";\n";
            if (idxen) {
                os << ind << "    uint _bstride = select((_bdesc.w & 0x80000000u) != 0u, _bdesc.w & 0x3FFFu, 0u);\n"
                   << ind << "    uint _baddr = select(_bstride > 0u, (" << s(0) << ") * _bstride, " << s(0) << ")";
                if (inst.src[1] != kInvalidIrValue) {
                    os << " + (" << s(1) << ")";
                }
                os << ";\n";
            } else {
                os << ind << "    uint _baddr = " << s(0) << ";\n";
            }
            auto emit_float4_store = [&]() {
                static constexpr char kSwiz[4] = {'x', 'y', 'z', 'w'};
                if (is_d16) {
                    for (uint32_t p = 0; p < comps; p += 2u) {
                        const uint32_t dst_r = vdst + (p / 2u);
                        if (dst_r >= ir.num_vgprs) break;
                        if (p + 1u < comps) {
                            os << ind << "    v[" << dst_r << "] = mendoza_pack_f16x2(_fv." << kSwiz[p]
                               << ", _fv." << kSwiz[p + 1u] << ");\n";
                        } else {
                            os << ind << "    v[" << dst_r << "] = f32tof16(_fv." << kSwiz[p] << ") & 0xFFFFu;\n";
                        }
                    }
                } else {
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        os << ind << "    v[" << (vdst + k) << "] = asuint(_fv." << kSwiz[k] << ");\n";
                    }
                }
            };
            auto emit_load_u32 = [&](const char* var_name, uint32_t extra_off) {
                os << ind << "    uint " << var_name << " = mendoza_buf_load(_bdesc, _al + " << extra_off << "u);\n"
                   << ind << "    if (_sh != 0u) { " << var_name << " = (" << var_name
                   << " >> _sh) | (mendoza_buf_load(_bdesc, _al + " << (extra_off + 4u)
                   << "u) << (32u - _sh)); }\n";
            };

            if (gfx10_fmt >= 0x01u && gfx10_fmt <= 0x06u) {
                // 8-bit 1-comp formats (unaligned byte offset safe)
                os << ind << "    uint _eff = _baddr + " << boff << "u;\n"
                   << ind << "    uint _raw = mendoza_buf_load(_bdesc, _eff & ~3u);\n"
                   << ind << "    uint _b0 = (_raw >> ((_eff & 3u) * 8u)) & 0xFFu;\n";
                if (gfx10_fmt == 0x01u) {
                    // BUF_FMT_8_UNORM
                    os << ind << "    float4 _fv = float4(float(_b0) * (1.0f / 255.0f), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x02u) {
                    // BUF_FMT_8_SNORM
                    os << ind << "    float4 _fv = float4(max(float(asint(_b0 << 24u) >> 24) / 127.0f, -1.0f), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x03u) {
                    // BUF_FMT_8_USCALED
                    os << ind << "    float4 _fv = float4(float(_b0), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x04u) {
                    // BUF_FMT_8_SSCALED
                    os << ind << "    float4 _fv = float4(float(asint(_b0 << 24u) >> 24), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x05u) {
                    // BUF_FMT_8_UINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        os << ind << "    v[" << (vdst + k) << "] = " << (k == 0u ? "_b0" : "0u") << ";\n";
                    }
                } else {
                    // 0x06u: BUF_FMT_8_SINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        os << ind << "    v[" << (vdst + k) << "] = "
                           << (k == 0u ? "asuint(asint(_b0 << 24u) >> 24)" : "0u") << ";\n";
                    }
                }
            } else if (gfx10_fmt >= 0x07u && gfx10_fmt <= 0x13u) {
                // 16-bit 1-comp and 8_8 2-comp formats (unaligned + 4B boundary crossing safe)
                os << ind << "    uint _eff = _baddr + " << boff << "u;\n"
                   << ind << "    uint _al = _eff & ~3u;\n"
                   << ind << "    uint _sh = (_eff & 3u) * 8u;\n"
                   << ind << "    uint _lo = mendoza_buf_load(_bdesc, _al);\n"
                   << ind << "    uint _w16 = (_lo >> _sh) & 0xFFFFu;\n"
                   << ind << "    if (_sh == 24u) { _w16 = ((_lo >> 24u) | (mendoza_buf_load(_bdesc, _al + 4u) << 8u)) & 0xFFFFu; }\n";
                if (gfx10_fmt == 0x07u) {
                    // BUF_FMT_16_UNORM
                    os << ind << "    float4 _fv = float4(float(_w16) * (1.0f / 65535.0f), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x08u) {
                    // BUF_FMT_16_SNORM
                    os << ind << "    float4 _fv = float4(max(float(asint(_w16 << 16u) >> 16) / 32767.0f, -1.0f), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x09u) {
                    // BUF_FMT_16_USCALED
                    os << ind << "    float4 _fv = float4(float(_w16), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x0Au) {
                    // BUF_FMT_16_SSCALED
                    os << ind << "    float4 _fv = float4(float(asint(_w16 << 16u) >> 16), 0.0f, 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x0Bu) {
                    // BUF_FMT_16_UINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        os << ind << "    v[" << (vdst + k) << "] = " << (k == 0u ? "_w16" : "0u") << ";\n";
                    }
                } else if (gfx10_fmt == 0x0Cu) {
                    // BUF_FMT_16_SINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        os << ind << "    v[" << (vdst + k) << "] = "
                           << (k == 0u ? "asuint(asint(_w16 << 16u) >> 16)" : "0u") << ";\n";
                    }
                } else if (gfx10_fmt == 0x0Du) {
                    // BUF_FMT_16_FLOAT
                    if (is_d16) {
                        if (vdst < ir.num_vgprs) os << ind << "    v[" << vdst << "] = _w16;\n";
                    } else {
                        os << ind << "    float4 _fv = float4(f16tof32(_w16), 0.0f, 0.0f, 1.0f);\n";
                        emit_float4_store();
                    }
                } else if (gfx10_fmt == 0x0Eu) {
                    // BUF_FMT_8_8_UNORM
                    os << ind << "    float4 _fv = float4(float(_w16 & 0xFFu), float((_w16 >> 8u) & 0xFFu), 0.0f, 255.0f) * (1.0f / 255.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x0Fu) {
                    // BUF_FMT_8_8_SNORM
                    os << ind << "    float4 _fv = float4("
                                 "max(float(asint(_w16 << 24u) >> 24) / 127.0f, -1.0f), "
                                 "max(float(asint(_w16 << 16u) >> 24) / 127.0f, -1.0f), 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x10u) {
                    // BUF_FMT_8_8_USCALED
                    os << ind << "    float4 _fv = float4(float(_w16 & 0xFFu), float((_w16 >> 8u) & 0xFFu), 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x11u) {
                    // BUF_FMT_8_8_SSCALED
                    os << ind << "    float4 _fv = float4(float(asint(_w16 << 24u) >> 24), float(asint(_w16 << 16u) >> 24), 0.0f, 1.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x12u) {
                    // BUF_FMT_8_8_UINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        if (k < 2u) {
                            os << ind << "    v[" << (vdst + k) << "] = (_w16 >> " << (k * 8u) << "u) & 0xFFu;\n";
                        } else {
                            os << ind << "    v[" << (vdst + k) << "] = 0u;\n";
                        }
                    }
                } else {
                    // 0x13u: BUF_FMT_8_8_SINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        if (k < 2u) {
                            const uint32_t lsh = 24u - k * 8u;
                            os << ind << "    v[" << (vdst + k) << "] = asuint(asint(_w16 << " << lsh << "u) >> 24);\n";
                        } else {
                            os << ind << "    v[" << (vdst + k) << "] = 0u;\n";
                        }
                    }
                }
            } else if (gfx10_fmt >= 0x38u && gfx10_fmt <= 0x3Du) {
                // 8_8_8_8_* (0x38 UNORM, 0x39 SNORM, 0x3A USCALED, 0x3B SSCALED, 0x3C UINT, 0x3D SINT)
                // Note: 0x3E is BUF_FMT_32_32_UINT in GFX10, handled by 32-bit else branch.
                os << ind << "    uint _eff = _baddr + " << boff << "u;\n"
                   << ind << "    uint _al = _eff & ~3u;\n"
                   << ind << "    uint _sh = (_eff & 3u) * 8u;\n";
                emit_load_u32("_raw", 0u);
                if (gfx10_fmt == 0x38u) {
                    os << ind << "    float4 _fv = float4(float(_raw & 0xFFu), float((_raw >> 8u) & 0xFFu), "
                                 "float((_raw >> 16u) & 0xFFu), float((_raw >> 24u) & 0xFFu)) * (1.0f / 255.0f);\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x39u) {
                    os << ind << "    float4 _fv = float4("
                                 "max(float(asint(_raw << 24u) >> 24) / 127.0f, -1.0f), "
                                 "max(float(asint(_raw << 16u) >> 24) / 127.0f, -1.0f), "
                                 "max(float(asint(_raw << 8u) >> 24) / 127.0f, -1.0f), "
                                 "max(float(asint(_raw) >> 24) / 127.0f, -1.0f));\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x3Au) {
                    os << ind << "    float4 _fv = float4(float(_raw & 0xFFu), float((_raw >> 8u) & 0xFFu), "
                                 "float((_raw >> 16u) & 0xFFu), float((_raw >> 24u) & 0xFFu));\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x3Bu) {
                    os << ind << "    float4 _fv = float4("
                                 "float(asint(_raw << 24u) >> 24), "
                                 "float(asint(_raw << 16u) >> 24), "
                                 "float(asint(_raw << 8u) >> 24), "
                                 "float(asint(_raw) >> 24));\n";
                    emit_float4_store();
                } else if (gfx10_fmt == 0x3Cu) {
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        os << ind << "    v[" << (vdst + k) << "] = (_raw >> " << (k * 8u) << "u) & 0xFFu;\n";
                    }
                } else {
                    // 0x3Du: 8_8_8_8_SINT
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        const uint32_t lsh = 24u - k * 8u;
                        os << ind << "    v[" << (vdst + k) << "] = asuint(asint(_raw << " << lsh << "u) >> 24);\n";
                    }
                }
            } else if ((gfx10_fmt >= 0x17u && gfx10_fmt <= 0x1Du) ||
                       (gfx10_fmt >= 0x41u && gfx10_fmt <= 0x47u)) {
                // 16_16_* (0x17..0x1D) and 16_16_16_16_* (0x41..0x47)
                // Note: 0x24 is BUF_FMT_10_11_11_FLOAT in GFX10 (not 16_16_FLOAT).
                const bool is_4ch = (gfx10_fmt >= 0x41u);
                const uint32_t kind = is_4ch ? (gfx10_fmt - 0x41u) : (gfx10_fmt - 0x17u);
                // kind: 0=UNORM, 1=SNORM, 2=USCALED, 3=SSCALED, 4=UINT, 5=SINT, 6=FLOAT
                os << ind << "    uint _eff = _baddr + " << boff << "u;\n"
                   << ind << "    uint _al = _eff & ~3u;\n"
                   << ind << "    uint _sh = (_eff & 3u) * 8u;\n";
                emit_load_u32("_r0", 0u);
                if (is_4ch && comps > 2u) {
                    emit_load_u32("_r1", 4u);
                } else {
                    os << ind << "    uint _r1 = 0u;\n";
                }
                if (kind == 0u) {
                    // UNORM16
                    if (is_4ch) {
                        os << ind << "    float4 _fv = float4(float(_r0 & 0xFFFFu), float(_r0 >> 16u), "
                                     "float(_r1 & 0xFFFFu), float(_r1 >> 16u)) * (1.0f / 65535.0f);\n";
                    } else {
                        os << ind << "    float4 _fv = float4(float(_r0 & 0xFFFFu) * (1.0f / 65535.0f), "
                                     "float(_r0 >> 16u) * (1.0f / 65535.0f), 0.0f, 1.0f);\n";
                    }
                    emit_float4_store();
                } else if (kind == 1u) {
                    // SNORM16
                    if (is_4ch) {
                        os << ind << "    float4 _fv = float4("
                                     "max(float(asint(_r0 << 16u) >> 16) / 32767.0f, -1.0f), "
                                     "max(float(asint(_r0) >> 16) / 32767.0f, -1.0f), "
                                     "max(float(asint(_r1 << 16u) >> 16) / 32767.0f, -1.0f), "
                                     "max(float(asint(_r1) >> 16) / 32767.0f, -1.0f));\n";
                    } else {
                        os << ind << "    float4 _fv = float4("
                                     "max(float(asint(_r0 << 16u) >> 16) / 32767.0f, -1.0f), "
                                     "max(float(asint(_r0) >> 16) / 32767.0f, -1.0f), 0.0f, 1.0f);\n";
                    }
                    emit_float4_store();
                } else if (kind == 2u) {
                    // USCALED16
                    if (is_4ch) {
                        os << ind << "    float4 _fv = float4(float(_r0 & 0xFFFFu), float(_r0 >> 16u), "
                                     "float(_r1 & 0xFFFFu), float(_r1 >> 16u));\n";
                    } else {
                        os << ind << "    float4 _fv = float4(float(_r0 & 0xFFFFu), float(_r0 >> 16u), 0.0f, 1.0f);\n";
                    }
                    emit_float4_store();
                } else if (kind == 3u) {
                    // SSCALED16
                    if (is_4ch) {
                        os << ind << "    float4 _fv = float4("
                                     "float(asint(_r0 << 16u) >> 16), float(asint(_r0) >> 16), "
                                     "float(asint(_r1 << 16u) >> 16), float(asint(_r1) >> 16));\n";
                    } else {
                        os << ind << "    float4 _fv = float4("
                                     "float(asint(_r0 << 16u) >> 16), float(asint(_r0) >> 16), 0.0f, 1.0f);\n";
                    }
                    emit_float4_store();
                } else if (kind == 4u) {
                    // UINT16
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        if (k == 0u)      os << ind << "    v[" << (vdst + k) << "] = _r0 & 0xFFFFu;\n";
                        else if (k == 1u) os << ind << "    v[" << (vdst + k) << "] = _r0 >> 16u;\n";
                        else if (k == 2u) os << ind << "    v[" << (vdst + k) << "] = " << (is_4ch ? "(_r1 & 0xFFFFu)" : "0u") << ";\n";
                        else              os << ind << "    v[" << (vdst + k) << "] = " << (is_4ch ? "(_r1 >> 16u)" : "0u") << ";\n";
                    }
                } else if (kind == 5u) {
                    // SINT16
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        if (k == 0u)      os << ind << "    v[" << (vdst + k) << "] = asuint(asint(_r0 << 16u) >> 16);\n";
                        else if (k == 1u) os << ind << "    v[" << (vdst + k) << "] = asuint(asint(_r0) >> 16);\n";
                        else if (k == 2u) os << ind << "    v[" << (vdst + k) << "] = " << (is_4ch ? "asuint(asint(_r1 << 16u) >> 16)" : "0u") << ";\n";
                        else              os << ind << "    v[" << (vdst + k) << "] = " << (is_4ch ? "asuint(asint(_r1) >> 16)" : "0u") << ";\n";
                    }
                } else {
                    // kind == 6u: FLOAT16
                    if (is_d16) {
                        if (vdst < ir.num_vgprs) os << ind << "    v[" << vdst << "] = _r0;\n";
                        if (is_4ch && comps > 2u && (vdst + 1u) < ir.num_vgprs) os << ind << "    v[" << (vdst + 1u) << "] = _r1;\n";
                    } else {
                        if (is_4ch) {
                            os << ind << "    float4 _fv = float4(f16tof32(_r0 & 0xFFFFu), f16tof32(_r0 >> 16u), "
                                         "f16tof32(_r1 & 0xFFFFu), f16tof32(_r1 >> 16u));\n";
                        } else {
                            os << ind << "    float4 _fv = float4(f16tof32(_r0 & 0xFFFFu), f16tof32(_r0 >> 16u), 0.0f, 1.0f);\n";
                        }
                        emit_float4_store();
                    }
                }
            } else if (gfx10_fmt == 0x32u || gfx10_fmt == 0x36u) {
                // BUF_FMT_2_10_10_10_UNORM (0x32) / BUF_FMT_2_10_10_10_UINT (0x36)
                os << ind << "    uint _eff = _baddr + " << boff << "u;\n"
                   << ind << "    uint _al = _eff & ~3u;\n"
                   << ind << "    uint _sh = (_eff & 3u) * 8u;\n";
                emit_load_u32("_raw", 0u);
                if (gfx10_fmt == 0x32u) {
                    os << ind << "    float4 _fv = float4("
                                 "float(_raw & 0x3FFu) * (1.0f / 1023.0f), "
                                 "float((_raw >> 10u) & 0x3FFu) * (1.0f / 1023.0f), "
                                 "float((_raw >> 20u) & 0x3FFu) * (1.0f / 1023.0f), "
                                 "float((_raw >> 30u) & 0x3u) * (1.0f / 3.0f));\n";
                    emit_float4_store();
                } else {
                    for (uint32_t k = 0; k < comps && (vdst + k) < ir.num_vgprs; ++k) {
                        if (k == 0u)      os << ind << "    v[" << (vdst + k) << "] = _raw & 0x3FFu;\n";
                        else if (k == 1u) os << ind << "    v[" << (vdst + k) << "] = (_raw >> 10u) & 0x3FFu;\n";
                        else if (k == 2u) os << ind << "    v[" << (vdst + k) << "] = (_raw >> 20u) & 0x3FFu;\n";
                        else              os << ind << "    v[" << (vdst + k) << "] = (_raw >> 30u) & 0x3u;\n";
                    }
                }
            } else {
                // 32-bit float/int formats (0x14..0x16, 0x3E..0x40, 0x48..0x4D) and fallback: contiguous DWORD loads
                const uint32_t count = (vdst < ir.num_vgprs) ? std::min(comps, ir.num_vgprs - vdst) : 0u;
                if (count == 1u) {
                    os << ind << "    v[" << vdst << "] = mendoza_buf_load(_bdesc, _baddr + " << boff << "u);\n";
                } else if (count > 1u) {
                    os << ind << "    uint _bbase = (_baddr + " << boff << "u) & ~3u;\n"
                       << ind << "    uint _bslot = mendoza_validate_desc(_bdesc.x, _bdesc.y, kMaxSrvUavCbvSlots, kKindMaskBufSrv);\n"
                       << ind << "    if (_bslot != 0u) {\n"
                       << ind << "        ByteAddressBuffer _bbuf = ResourceDescriptorHeap[NonUniformResourceIndex(_bslot)];\n";
                    if (count == 4u) {
                        os << ind << "        uint4 _bv = _bbuf.Load4(_bbase);\n"
                           << ind << "        v[" << (vdst + 0u) << "] = _bv.x; v[" << (vdst + 1u) << "] = _bv.y; "
                           << "v[" << (vdst + 2u) << "] = _bv.z; v[" << (vdst + 3u) << "] = _bv.w;\n";
                    } else if (count == 3u) {
                        os << ind << "        uint3 _bv = _bbuf.Load3(_bbase);\n"
                           << ind << "        v[" << (vdst + 0u) << "] = _bv.x; v[" << (vdst + 1u) << "] = _bv.y; v[" << (vdst + 2u) << "] = _bv.z;\n";
                    } else {
                        os << ind << "        uint2 _bv = _bbuf.Load2(_bbase);\n"
                           << ind << "        v[" << (vdst + 0u) << "] = _bv.x; v[" << (vdst + 1u) << "] = _bv.y;\n";
                    }
                    os << ind << "    } else {\n";
                    for (uint32_t j = 0; j < count; ++j) {
                        os << ind << "        v[" << (vdst + j) << "] = 0u;\n";
                    }
                    os << ind << "    }\n";
                }
            }
            os << ind << "}\n";
            break;
        }
        case IrOp::BufferStore: {
            const uint32_t srsrc = inst.imm0;
            const uint32_t boff  = inst.imm1;
            const bool     idxen = (inst.imm2 & 0x100u) != 0u;
            const uint32_t comps = std::min(inst.imm2 & 0xFFu, 4u);
            const uint32_t vreg  = inst.imm3;
            const uint32_t count = (vreg < ir.num_vgprs) ? std::min(comps, ir.num_vgprs - vreg) : 0u;
            if (count == 0u) break;
            const std::string desc = sgpr_desc4(srsrc);
            if (ir.stage == ShaderStage::Mesh) {
                os << ind << "if (_exec != 0u) {\n";
            } else {
                os << ind << "{\n";
            }
            os << ind << "    uint4 _bdesc = " << desc << ";\n";
            if (idxen) {
                os << ind << "    uint _bstride = select((_bdesc.w & 0x80000000u) != 0u, _bdesc.w & 0x3FFFu, 0u);\n"
                   << ind << "    uint _baddr = select(_bstride > 0u, (" << s(0) << ") * _bstride, " << s(0) << ");\n";
            } else {
                os << ind << "    uint _baddr = " << s(0) << ";\n";
            }
            if (count == 1u) {
                os << ind << "    mendoza_buf_store(_bdesc, _baddr + " << boff << "u, v[" << vreg << "]);\n";
            } else {
                os << ind << "    uint _bbase = (_baddr + " << boff << "u) & ~3u;\n"
                   << ind << "    uint _bslot = mendoza_validate_desc(_bdesc.x, _bdesc.y, kMaxSrvUavCbvSlots, kKindMaskBufUav);\n"
                   << ind << "    if (_bslot != 0u) {\n"
                   << ind << "        RWByteAddressBuffer _bbuf = ResourceDescriptorHeap[NonUniformResourceIndex(_bslot)];\n";
                if (count == 4u) {
                    os << ind << "        _bbuf.Store4(_bbase, uint4(v[" << (vreg + 0u) << "], v[" << (vreg + 1u)
                       << "], v[" << (vreg + 2u) << "], v[" << (vreg + 3u) << "]));\n";
                } else if (count == 3u) {
                    os << ind << "        _bbuf.Store3(_bbase, uint3(v[" << (vreg + 0u) << "], v[" << (vreg + 1u)
                       << "], v[" << (vreg + 2u) << "]));\n";
                } else {
                    os << ind << "        _bbuf.Store2(_bbase, uint2(v[" << (vreg + 0u) << "], v[" << (vreg + 1u) << "]));\n";
                }
                os << ind << "    }\n";
            }
            os << ind << "}\n";
            break;
        }
        case IrOp::BufferAtomic: {
            const uint32_t srsrc = inst.imm0;
            const uint32_t kind  = inst.imm1;
            const uint32_t boff  = inst.imm2;
            const uint32_t vdst  = std::min(inst.imm3, ir.num_vgprs - 1u);
            if (ir.stage == ShaderStage::Mesh) {
                os << ind << "if (_exec != 0u) { v[" << vdst << "] = mendoza_buf_atomic(" << sgpr_desc4(srsrc)
                   << ", " << s(0) << " + " << boff << "u, " << s(1) << ", " << kind << "u); }\n";
            } else {
                os << ind << "v[" << vdst << "] = mendoza_buf_atomic(" << sgpr_desc4(srsrc)
                   << ", " << s(0) << " + " << boff << "u, " << s(1) << ", " << kind << "u);\n";
            }
            break;
        }
        case IrOp::ImageSample: {
            const uint32_t srsrc    = inst.imm0;
            const uint32_t ssamp    = inst.imm1;
            const bool     is_d16   = (inst.imm2 & 0x100u) != 0u;
            const uint32_t mimg_dim = (inst.imm2 >> 12u) & 0x7u;
            const uint32_t dmask    = (inst.imm2 & 0xFu) ? (inst.imm2 & 0xFu) : 0xFu;
            const uint32_t vdst     = inst.imm3;
            os << ind << "{\n";
            if (mimg_dim == 0u) {
                os << ind << "    float4 _tex = mendoza_img_sample_1d(" << sgpr_desc4(srsrc) << ", "
                   << sgpr_desc4(ssamp) << ", asfloat(" << s(0) << "), asfloat(" << s(2) << "));\n";
            } else if (mimg_dim == 2u) {
                os << ind << "    float4 _tex = mendoza_img_sample_3d(" << sgpr_desc4(srsrc) << ", "
                   << sgpr_desc4(ssamp) << ", float3(asfloat(" << s(0) << "), asfloat(" << s(1)
                   << "), asfloat(" << s(2) << ")), 0.0f);\n";
            } else if (mimg_dim == 5u) {
                os << ind << "    float4 _tex = mendoza_img_sample_2d_array(" << sgpr_desc4(srsrc) << ", "
                   << sgpr_desc4(ssamp) << ", float3(asfloat(" << s(0) << "), asfloat(" << s(1)
                   << "), asfloat(" << s(2) << ")), 0.0f);\n";
            } else {
                os << ind << "    float4 _tex = mendoza_img_sample(" << sgpr_desc4(srsrc) << ", "
                   << sgpr_desc4(ssamp) << ", float2(asfloat(" << s(0) << "), asfloat(" << s(1)
                   << ")), asfloat(" << s(2) << "));\n";
            }
            static constexpr char kSwiz[4] = {'x', 'y', 'z', 'w'};
            if (is_d16) {
                char chans[4]{};
                uint32_t nch = 0;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (dmask & (1u << c)) chans[nch++] = kSwiz[c];
                }
                for (uint32_t p = 0; p < nch; p += 2u) {
                    const uint32_t dst_r = vdst + (p / 2u);
                    if (dst_r >= ir.num_vgprs) break;
                    if (p + 1u < nch) {
                        os << ind << "    v[" << dst_r << "] = mendoza_pack_f16x2(_tex." << chans[p]
                           << ", _tex." << chans[p + 1u] << ");\n";
                    } else {
                        os << ind << "    v[" << dst_r << "] = f32tof16(_tex." << chans[p] << ") & 0xFFFFu;\n";
                    }
                }
            } else {
                uint32_t out_i = 0;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if ((dmask & (1u << c)) && (vdst + out_i) < ir.num_vgprs) {
                        os << ind << "    v[" << (vdst + out_i) << "] = asuint(_tex." << kSwiz[c] << ");\n";
                        ++out_i;
                    }
                }
            }
            os << ind << "}\n";
            break;
        }
        case IrOp::ImageLoad: {
            const uint32_t srsrc    = inst.imm0;
            const bool     is_d16   = (inst.imm1 & 0x100u) != 0u;
            const uint32_t mimg_dim = (inst.imm1 >> 12u) & 0x7u;
            const uint32_t dmask    = (inst.imm1 & 0xFu) ? (inst.imm1 & 0xFu) : 0xFu;
            const uint32_t vdst     = inst.imm2;
            os << ind << "{\n";
            if (mimg_dim == 0u) {
                os << ind << "    float4 _tex = mendoza_img_load_1d(" << sgpr_desc4(srsrc)
                   << ", int2(asint(" << s(0) << "), asint(" << s(2) << ")));\n";
            } else if (mimg_dim == 5u) {
                os << ind << "    float4 _tex = mendoza_img_load_2d_array(" << sgpr_desc4(srsrc)
                   << ", int4(asint(" << s(0) << "), asint(" << s(1) << "), asint(" << s(2) << "), 0));\n";
            } else if (mimg_dim == 2u) {
                os << ind << "    float4 _tex = mendoza_img_load_3d(" << sgpr_desc4(srsrc)
                   << ", int4(asint(" << s(0) << "), asint(" << s(1) << "), asint(" << s(2) << "), 0));\n";
            } else {
                os << ind << "    float4 _tex = mendoza_img_load(" << sgpr_desc4(srsrc)
                   << ", int3(asint(" << s(0) << "), asint(" << s(1) << "), asint(" << s(2) << ")));\n";
            }
            static constexpr char kSwiz[4] = {'x', 'y', 'z', 'w'};
            if (is_d16) {
                char chans[4]{};
                uint32_t nch = 0;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if (dmask & (1u << c)) chans[nch++] = kSwiz[c];
                }
                for (uint32_t p = 0; p < nch; p += 2u) {
                    const uint32_t dst_r = vdst + (p / 2u);
                    if (dst_r >= ir.num_vgprs) break;
                    if (p + 1u < nch) {
                        os << ind << "    v[" << dst_r << "] = mendoza_pack_f16x2(_tex." << chans[p]
                           << ", _tex." << chans[p + 1u] << ");\n";
                    } else {
                        os << ind << "    v[" << dst_r << "] = f32tof16(_tex." << chans[p] << ") & 0xFFFFu;\n";
                    }
                }
            } else {
                uint32_t out_i = 0;
                for (uint32_t c = 0; c < 4u; ++c) {
                    if ((dmask & (1u << c)) && (vdst + out_i) < ir.num_vgprs) {
                        os << ind << "    v[" << (vdst + out_i) << "] = asuint(_tex." << kSwiz[c] << ");\n";
                        ++out_i;
                    }
                }
            }
            os << ind << "}\n";
            break;
        }
        case IrOp::ImageStore: {
            const uint32_t srsrc = inst.imm0;
            const uint32_t vreg  = inst.imm2;
            const uint32_t v0 = std::min(vreg + 0u, ir.num_vgprs - 1u);
            const uint32_t v1 = std::min(vreg + 1u, ir.num_vgprs - 1u);
            const uint32_t v2 = std::min(vreg + 2u, ir.num_vgprs - 1u);
            const uint32_t v3 = std::min(vreg + 3u, ir.num_vgprs - 1u);
            os << ind << "mendoza_img_store(" << sgpr_desc4(srsrc)
               << ", uint2(" << s(0) << ", " << s(1) << "), float4(asfloat(v[" << v0 << "]), asfloat(v["
               << v1 << "]), asfloat(v[" << v2 << "]), asfloat(v[" << v3 << "])));\n";
            break;
        }

        // LDS & Barriers (Compute & Mesh)
        case IrOp::LdsLoad:
            if ((ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) && ir.uses_lds) {
                const uint32_t lds_mask = (ir.stage == ShaderStage::Mesh) ? 4095u : 8191u;
                for (uint32_t k = 0; k < inst.imm1 && (inst.imm2 + k) < ir.num_vgprs; ++k) {
                    os << ind << "v[" << (inst.imm2 + k) << "] = g_lds[((" << s(0) << " + "
                       << (inst.imm0 + k * 4u) << "u) >> 2u) & " << lds_mask << "u];\n";
                }
            }
            break;
        case IrOp::LdsStore:
            if ((ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) && ir.uses_lds) {
                const uint32_t lds_mask = (ir.stage == ShaderStage::Mesh) ? 4095u : 8191u;
                const char* eg = (ir.stage == ShaderStage::Mesh) ? "if (_exec != 0u) { " : "";
                const char* ec = (ir.stage == ShaderStage::Mesh) ? " }" : "";
                os << ind << eg << "g_lds[((" << s(0) << " + " << inst.imm0 << "u) >> 2u) & " << lds_mask << "u] = " << s(1) << ";" << ec << "\n";
                if (inst.imm1 >= 2u && inst.src[2] != kInvalidIrValue) {
                    os << ind << eg << "g_lds[((" << s(0) << " + " << (inst.imm0 + 4u) << "u) >> 2u) & " << lds_mask << "u] = " << s(2) << ";" << ec << "\n";
                }
            }
            break;
        case IrOp::LdsAtomic:
            if ((ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) && ir.uses_lds) {
                const uint32_t lds_mask = (ir.stage == ShaderStage::Mesh) ? 4095u : 8191u;
                const uint32_t vdst = std::min(inst.imm2, ir.num_vgprs - 1u);
                const char* fn = "InterlockedAdd";
                if (inst.imm1 == 1u) fn = "InterlockedMin";
                else if (inst.imm1 == 2u) fn = "InterlockedMax";
                else if (inst.imm1 == 3u) fn = "InterlockedAnd";
                else if (inst.imm1 == 4u) fn = "InterlockedOr";
                else if (inst.imm1 == 5u) fn = "InterlockedXor";
                else if (inst.imm1 == 6u) fn = "InterlockedExchange";
                const char* eg = (ir.stage == ShaderStage::Mesh) ? "if (_exec != 0u) " : "";
                os << ind << eg << "{ uint _prev = 0u; " << fn << "(g_lds[((" << s(0) << " + " << inst.imm0
                   << "u) >> 2u) & " << lds_mask << "u], " << s(1) << ", _prev); v[" << vdst << "] = _prev; }\n";
            }
            break;
        case IrOp::GroupBarrier:
            if (ir.stage == ShaderStage::Mesh && ir.blocks.size() > 1u) {
                // Multi-block Mesh lockstep: actual GroupMemoryBarrierWithGroupSync() executes
                // uniformly at top-level of the dispatch loop (Candado 1).
                os << ind << "_want_bar = true;\n";
            } else if (ir.stage == ShaderStage::Compute || ir.stage == ShaderStage::Mesh) {
                // GroupMemoryBarrierWithGroupSync() inside a divergent switch(_pc) CFG loop
                // causes an immediate GPU threadgroup deadlock (DXGI_ERROR_DEVICE_HUNG) when
                // lanes take different branches or exit early. Keep full GroupSync for
                // single-block uniform shaders and use non-deadlocking GroupMemoryBarrier()
                // inside multi-block CFG dispatch loops.
                if (ir.blocks.size() <= 1u) {
                    os << ind << "GroupMemoryBarrierWithGroupSync();\n";
                } else {
                    os << ind << "GroupMemoryBarrier();\n";
                }
            }
            break;

        // Stage Exports
        case IrOp::ExportPos0:
            if (ir.stage == ShaderStage::Vertex) {
                os << ind << "_out.pos = float4(" << s(0) << ", " << s(1) << ", " << s(2) << ", " << s(3) << ");\n";
            } else if (ir.stage == ShaderStage::Mesh) {
                os << ind << "if (_exec != 0u) { _ms_vout.pos = float4(" << s(0) << ", " << s(1) << ", " << s(2) << ", " << s(3) << "); _ms_wrote_v = true; }\n";
            }
            break;
        case IrOp::ExportParam:
            if (ir.stage == ShaderStage::Vertex && inst.imm0 < max_params) {
                os << ind << "_out.p" << inst.imm0 << " = float4("
                   << s(0) << ", " << s(1) << ", " << s(2) << ", " << s(3) << ");\n";
            } else if (ir.stage == ShaderStage::Mesh && inst.imm0 < max_params) {
                os << ind << "if (_exec != 0u) { _ms_vout.p" << inst.imm0 << " = float4("
                   << s(0) << ", " << s(1) << ", " << s(2) << ", " << s(3) << "); _ms_wrote_v = true; }\n";
            }
            break;
        case IrOp::ExportPrim:
            if (ir.stage == ShaderStage::Mesh) {
                os << ind << "if (_exec != 0u) { uint _pr = " << s(0) << ";\n"
                   << ind << "  if ((_pr & 0x80000000u) == 0u) {\n"
                   << ind << "    _ms_prim = uint3(_pr & 0x3FFu, (_pr >> 10u) & 0x3FFu, (_pr >> 20u) & 0x3FFu);\n"
                   << ind << "    _ms_wrote_p = true;\n"
                   << ind << "  }\n"
                   << ind << "}\n";
            }
            break;
        case IrOp::MeshAllocReq:
            if (ir.stage == ShaderStage::Mesh) {
                os << ind << "if (sv_gidx == 0u) {\n"
                   << ind << "    uint _alloc_m0 = " << s(0) << ";\n"
                   << ind << "    uint _av = _alloc_m0 & 0x7FFu;\n"
                   << ind << "    uint _ap = (_alloc_m0 >> 12u) & 0x7FFu;\n"
                   << ind << "    if (_av > 0u) InterlockedMax(_g_ms_vcnt, _av);\n"
                   << ind << "    if (_ap > 0u) InterlockedMax(_g_ms_pcnt, _ap);\n"
                   << ind << "}\n";
            }
            break;
        case IrOp::ExportMrt:
            if (ir.stage == ShaderStage::Pixel && inst.imm0 < max_mrts) {
                if (inst.imm1 != 0u) { // FP16x2 compressed export in src[0], src[1]
                    os << ind << "_out.mrt" << inst.imm0 << " = float4("
                       << "f16tof32(asuint(" << s(0) << ") & 0xFFFFu), "
                       << "f16tof32(asuint(" << s(0) << ") >> 16u), "
                       << "f16tof32(asuint(" << s(1) << ") & 0xFFFFu), "
                       << "f16tof32(asuint(" << s(1) << ") >> 16u));\n";
                } else {
                    os << ind << "_out.mrt" << inst.imm0 << " = float4("
                       << s(0) << ", " << s(1) << ", " << s(2) << ", " << s(3) << ");\n";
                }
            }
            break;
        case IrOp::ExportDepth:
            if (ir.stage == ShaderStage::Pixel && ir.exports_depth) {
                os << ind << "_out.depth = " << s(0) << ";\n";
            }
            break;
        case IrOp::Discard:
            if (ir.stage == ShaderStage::Pixel) {
                os << ind << "discard;\n";
            }
            break;
        case IrOp::EndPgm:
            break;
    }
}

void emit_block_branch(std::ostringstream& os, const IrBlock& blk, const char* ind) {
    if (blk.ends_with_endpgm) {
        os << ind << "_pc = 0xFFFFFFFFu; break;\n";
        return;
    }
    const std::string ft = (blk.succ_fallthrough >= 0)
        ? (std::to_string(blk.succ_fallthrough) + "u")
        : "0xFFFFFFFFu";
    const std::string br = (blk.succ_branch >= 0)
        ? (std::to_string(blk.succ_branch) + "u")
        : "0xFFFFFFFFu";

    switch (blk.branch_cond) {
        case CfgBranchCond::None:
            os << ind << "_pc = " << ft << "; break;\n";
            break;
        case CfgBranchCond::Unconditional:
            os << ind << "_pc = " << br << "; break;\n";
            break;
        case CfgBranchCond::Scc0:
            os << ind << "_pc = select(_scc == 0u, " << br << ", " << ft << "); break;\n";
            break;
        case CfgBranchCond::Scc1:
            os << ind << "_pc = select(_scc != 0u, " << br << ", " << ft << "); break;\n";
            break;
        case CfgBranchCond::VccZ:
            os << ind << "_pc = select(_vcc == 0u, " << br << ", " << ft << "); break;\n";
            break;
        case CfgBranchCond::VccNZ:
            os << ind << "_pc = select(_vcc != 0u, " << br << ", " << ft << "); break;\n";
            break;
        case CfgBranchCond::ExecZ:
            os << ind << "_pc = select(_exec == 0u, " << br << ", " << ft << "); break;\n";
            break;
        case CfgBranchCond::ExecNZ:
            os << ind << "_pc = select(_exec != 0u, " << br << ", " << ft << "); break;\n";
            break;
    }
}

} // namespace detail

bool emit_hlsl_sm66(const IrProgram& ir, uint64_t shader_hash, HlslEmitResult& out) {
    using namespace mendoza::gpu::rdna2;
    using namespace detail;
    out = HlslEmitResult{};
    if (ir.blocks.empty()) {
        return false;
    }

    if (ir.stage == ShaderStage::Mesh) {
        return emit_hlsl_mesh_sm66(ir, shader_hash, out);
    }

    switch (ir.stage) {
        case ShaderStage::Vertex:  out.target_profile = "vs_6_6"; break;
        case ShaderStage::Pixel:   out.target_profile = "ps_6_6"; break;
        case ShaderStage::Compute: out.target_profile = "cs_6_6"; break;
        default: return false;
    }

    const uint32_t max_vs_params = std::min(highest_bit_plus_one(ir.param_export_mask, 16u), 16u);
    const uint32_t max_ps_params = std::min(highest_bit_plus_one(ir.vinterp_attr_mask, 16u), 16u);
    const uint32_t max_mrts      = std::clamp(highest_bit_plus_one(ir.mrt_export_mask, 8u), 1u, 8u);

    out.rtv_count  = (ir.stage == ShaderStage::Pixel) ? max_mrts : 0u;
    out.uses_depth = (ir.stage == ShaderStage::Pixel) && ir.exports_depth;

    std::ostringstream os;
    emit_common_preamble(os, ir, shader_hash);

    // Stage IO structs & entry point signature
    if (ir.stage == ShaderStage::Vertex) {
        os << "struct VSOut {\n"
           << "    float4 pos : SV_Position;\n";
        for (uint32_t i = 0; i < max_vs_params; ++i) {
            os << "    float4 p" << i << " : TEXCOORD" << i << ";\n";
        }
        os << "};\n\n"
           << "VSOut main(uint sv_vid : SV_VertexID, uint sv_iid : SV_InstanceID) {\n"
           << "    VSOut _out = (VSOut)0;\n"
           << "    _out.pos = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
    } else if (ir.stage == ShaderStage::Pixel) {
        os << "struct PSIn {\n"
           << "    float4 pos : SV_Position;\n";
        for (uint32_t i = 0; i < max_ps_params; ++i) {
            os << "    float4 p" << i << " : TEXCOORD" << i << ";\n";
        }
        os << "};\n\n"
           << "struct PSOut {\n";
        for (uint32_t i = 0; i < max_mrts; ++i) {
            os << "    float4 mrt" << i << " : SV_Target" << i << ";\n";
        }
        if (ir.exports_depth) {
            os << "    float depth : SV_Depth;\n";
        }
        os << "};\n\n"
           << "PSOut main(PSIn _in) {\n"
           << "    PSOut _out = (PSOut)0;\n"
           << "    _out.mrt0 = float4(0.0f, 0.0f, 0.0f, 1.0f);\n";
        if (ir.exports_depth) {
            os << "    _out.depth = 1.0f;\n";
        }
    } else { // Compute
        os << "[numthreads(" << ir.cs_threads_x << ", " << ir.cs_threads_y << ", " << ir.cs_threads_z << ")]\n"
           << "void main(uint3 sv_dtid : SV_DispatchThreadID, uint3 sv_gtid : SV_GroupThreadID, "
           << "uint3 sv_gid : SV_GroupID, uint sv_gidx : SV_GroupIndex) {\n";
    }

    // Register files initialized with RDNA2 ABI entry conventions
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
       << "    uint _scc = 0u, _vcc = 0u, _exec = 0xFFFFFFFFu, _m0 = 0u;\n";

    if (ir.stage == ShaderStage::Vertex) {
        os << "    v[0] = sv_vid;\n"
           << "    v[3] = sv_iid;\n";
    } else if (ir.stage == ShaderStage::Pixel) {
        os << "    v[1] = (((uint)_in.pos.y & 0xFFFFu) << 16u) | ((uint)_in.pos.x & 0xFFFFu);\n";
        if (ir.ps_v2_pos_fixed_pt) {
            os << "    v[2] = (((uint)_in.pos.y & 0xFFFFu) << 16u) | ((uint)_in.pos.x & 0xFFFFu);\n";
        } else {
            os << "    v[2] = asuint(_in.pos.x);\n";
        }
        os << "    v[3] = asuint(_in.pos.y);\n"
           << "    v[4] = asuint(_in.pos.z);\n"
           << "    v[5] = asuint(_in.pos.w);\n";
    } else {
        uint32_t cs_sgpr_read_mask = 0u;
        auto mark_sgpr = [&](uint32_t idx) {
            if (idx < 32u) cs_sgpr_read_mask |= (1u << idx);
        };
        auto mark_sgpr4 = [&](uint32_t base) {
            for (uint32_t k = 0u; k < 4u; ++k) {
                mark_sgpr(std::min(base + k, ir.num_sgprs - 1u));
            }
        };
        for (const auto& blk : ir.blocks) {
            for (const auto& inst : blk.insts) {
                switch (inst.op) {
                    case IrOp::ReadReg:
                        if (static_cast<IrRegFile>(inst.imm0) == IrRegFile::SGPR) {
                            mark_sgpr(inst.imm1);
                        }
                        break;
                    case IrOp::SmemLoad:
                    case IrOp::BufferLoad:
                    case IrOp::TBufferLoadFmt:
                    case IrOp::BufferStore:
                    case IrOp::BufferAtomic:
                    case IrOp::ImageLoad:
                    case IrOp::ImageStore:
                        mark_sgpr4(inst.imm0);
                        break;
                    case IrOp::ImageSample:
                        mark_sgpr4(inst.imm0);
                        mark_sgpr4(inst.imm1);
                        break;
                    default:
                        break;
                }
            }
        }
        os << "    v[0] = sv_gtid.x;\n"
           << "    v[1] = sv_gtid.y;\n"
           << "    v[2] = sv_gtid.z;\n"
           << "    v[3] = sv_dtid.x;\n"
           << "    v[4] = sv_dtid.y;\n"
           << "    v[5] = sv_dtid.z;\n"
           << "    v[6] = sv_gidx;\n"
           << "    uint _tgi_tag = s[31];\n"
           << "    bool _tgi_has = ((_tgi_tag & 0xFFFFFF00u) == 0x54474900u);\n"
           << "    uint _tgi_raw = _tgi_tag & 0x1Fu;\n"
           << "    uint _tgi_ok = uint(_tgi_has) & uint(_tgi_raw >= 1u) & uint(_tgi_raw <= 28u);\n"
           << "    uint _tgi_b = select(_tgi_ok != 0u, _tgi_raw, 12u);\n"
           << "    s[31] = select(_tgi_has, 0u, _tgi_tag);\n";
        const uint32_t max_r = (ir.num_sgprs > 1u) ? std::min<uint32_t>(30u, ir.num_sgprs - 1u) : 0u;
        for (uint32_t r = 1u; r <= max_r; ++r) {
            if ((cs_sgpr_read_mask & (1u << r)) == 0u) continue;
            os << "    s[" << r << "] = select(_tgi_b == " << r << "u, sv_gid.x, ";
            if (r >= 2u) {
                os << "select(_tgi_b == " << (r - 1u) << "u, sv_gid.y, ";
            }
            if (r >= 3u) {
                os << "select(_tgi_b == " << (r - 2u) << "u, sv_gid.z, s[" << r << "])";
            } else {
                os << "s[" << r << "]";
            }
            if (r >= 2u) {
                os << ")";
            }
            os << ");\n";
        }
    }

    const uint32_t max_params = (ir.stage == ShaderStage::Vertex) ? max_vs_params : max_ps_params;

    if (ir.blocks.size() == 1u) {
        for (const auto& inst : ir.blocks[0].insts) {
            emit_ir_inst(os, inst, ir, max_params, max_mrts, "    ");
        }
    } else {
        os << "    uint _pc = 0u;\n"
           << "    [loop] for (uint _iter = 0u; _iter < 1024u; ++_iter) {\n"
           << "        if (_pc == 0xFFFFFFFFu) break;\n"
           << "        switch (_pc) {\n";
        for (const auto& blk : ir.blocks) {
            os << "            case " << blk.id << "u: {\n";
            for (const auto& inst : blk.insts) {
                emit_ir_inst(os, inst, ir, max_params, max_mrts, "                ");
            }
            emit_block_branch(os, blk, "                ");
            os << "            }\n";
        }
        os << "            default: _pc = 0xFFFFFFFFu; break;\n"
           << "        }\n"
           << "    }\n";
    }

    if (ir.stage == ShaderStage::Vertex || ir.stage == ShaderStage::Pixel) {
        os << "    return _out;\n";
    }
    os << "}\n";

    out.hlsl_source = os.str();
    out.ok          = true;
    return true;
}

} // namespace mendoza::shader

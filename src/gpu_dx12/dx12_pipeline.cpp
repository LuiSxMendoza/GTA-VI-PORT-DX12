// ============================================================================
//  Mendoza | GTA VI — DX12 Pipeline State & Async DXIL Compilation Manager (M3)
// ============================================================================

#include "dx12_pipeline.h"

#include "audio/bink_video_bridge.h"
#include "dx12_com_wrappers.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/dxil_translator.h"
#include "shader_dxil/rdna2/rdna2_decoder.h"
#include "shader_dxil/rdna2/rdna2_pso_parser.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace mendoza::gpu {

namespace {

using namespace mendoza::gpu::rdna2;

constexpr uint32_t kMaxAsyncWorkers        = 6; // R2d: #0..#1 isolated Fast-Path (cost==0 + variants), #2..#5 cold DXC pool
constexpr uint32_t kFastPathWorkerCount    = 2;
constexpr uint32_t kMaxPendingJobs         = 16384;
constexpr uint32_t kMaxEagerGfxCsJobs      = 32;
constexpr uint32_t kMaxCachedEagerJobs     = 2048;
constexpr size_t   kMaxEagerGfxCsCodeBytes = 4096u;
constexpr uint32_t kMaxEagerMeshJobs       = 2;
constexpr size_t   kMaxEagerMeshCodeBytes  = 8192u;
constexpr size_t   kFastLaneMaxCodeBytes   = 2048u;
/// R13 lane bands (total RDNA2 bytes of the stages that still need lifting).
constexpr size_t   kWorkerSmallBandBytes   = 4096u;   // workers #1..#3
constexpr size_t   kWorkerMediumBandBytes  = 24576u;  // worker #4 (and fallback for everyone else)
/// R2c: threshold (in RDNA2 bytes of a pending uncached stage) above which a job is
/// treated as heavy/mega: isolated to 1 concurrent worker while fast hot jobs exist,
/// scaling up to 3 concurrent workers once fast jobs are drained (keeping fast-path workers free).
constexpr size_t   kMegaStageBytesThreshold = 32768u;
constexpr uint32_t kMaxMegaWhileFastPending = 1u;
constexpr uint32_t kMaxMegaWhenNoFast       = 3u;

constexpr uint64_t make_stage_cache_key(uint32_t stage_kind, uint64_t hash) noexcept {
    return hash ^ (static_cast<uint64_t>(stage_kind) * 0x9E3779B97F4A7C15ULL);
}

/// Remaining cost of one stage: bytes still to lift, or 0 when already compiled on disk/RAM.
size_t pending_stage_cost(uint32_t stage_kind, uint64_t hash, size_t bytes,
                          const std::unordered_set<uint64_t>& completed) {
    if (hash == 0u || bytes == 0u) return 0u;
    if (completed.find(make_stage_cache_key(stage_kind, hash)) != completed.end()) return 0u;
    return bytes;
}

uint32_t parse_stage_kind_from_prefix(const std::string& fname, size_t prefix_len) {
    if (prefix_len < 6u) return 0u;
    if (fname.compare(0u, prefix_len, "vs_6_6") == 0) return 1u;
    if (fname.compare(0u, prefix_len, "ps_6_6") == 0) return 2u;
    if (fname.compare(0u, prefix_len, "cs_6_6") == 0) return 3u;
    if (fname.compare(0u, prefix_len, "ms_6_6") == 0) return 4u;
    return 0u;
}

bool parse_hex_u64_exact(const std::string& s, size_t pos, size_t len, uint64_t& out) {
    if (pos + len > s.size() || len == 0u || len > 16u) return false;
    uint64_t v = 0u;
    for (size_t i = 0; i < len; ++i) {
        const char c = s[pos + i];
        uint64_t d = 0u;
        if (c >= '0' && c <= '9') d = static_cast<uint64_t>(c - '0');
        else if (c >= 'a' && c <= 'f') d = static_cast<uint64_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = static_cast<uint64_t>(c - 'A' + 10);
        else return false;
        v = (v << 4u) | d;
    }
    out = v;
    return true;
}

uint64_t fnv1a_bytes(const void* data, size_t len, uint64_t seed = 14695981039346656037ULL) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

std::wstring make_lib_key_w(const char* prefix, uint64_t a, uint64_t b) {
    wchar_t buf[112]{};
    swprintf_s(buf, L"%hs_%08X_%016llX_%016llX",
               prefix,
               mendoza::shader::current_lifter_abi_hash(),
               static_cast<unsigned long long>(a),
               static_cast<unsigned long long>(b));
    return buf;
}

bool try_extract_stage_from_bytecode(const void* ptr,
                                     size_t size,
                                     ShaderStage stage_hint,
                                     std::vector<uint8_t>& out_code,
                                     uint64_t& out_hash) {
    if (!ptr || size < 16 || size > (4u * 1024u * 1024u)) return false;
    if (!com_is_mem_readable(ptr, size)) return false;

    const auto* bytes = static_cast<const uint8_t*>(ptr);
    if (size >= 4 && std::memcmp(bytes, "DXBC", 4) == 0) {
        XboxShaderStageInfo stage_info{};
        std::vector<uint8_t> extracted;
        if (extract_fssm_rdna2_from_dxbc(bytes, size, stage_hint, extracted, stage_info) &&
            !extracted.empty()) {
            out_code = std::move(extracted);
            stage_info.code_ptr = out_code.data();
            stage_info.code_size = out_code.size();
            out_hash = compute_rdna2_shader_hash(stage_info);
            return true;
        }
        return false;
    }

    const uint32_t prologue = detect_xbox_shader_prologue(bytes, size);
    if (prologue > 0 || (size >= 8 && (size % 4u) == 0u)) {
        out_code.assign(bytes, bytes + size);
        XboxShaderStageInfo si{};
        si.stage = stage_hint;
        si.code_ptr = out_code.data();
        si.code_size = out_code.size();
        si.prologue_bytes = prologue;
        out_hash = compute_rdna2_shader_hash(si);
        return true;
    }
    return false;
}

bool safe_copy_xbox_stage(const XboxShaderStageInfo& src,
                          std::vector<uint8_t>& out_code,
                          uint64_t& out_hash) {
    if (!src.code_ptr || src.code_size < 4 || src.code_size > (4u * 1024u * 1024u)) {
        return false;
    }
    if (!com_is_mem_readable(src.code_ptr, src.code_size)) return false;
    const auto* bytes = static_cast<const uint8_t*>(src.code_ptr);
    out_code.assign(bytes, bytes + src.code_size);
    XboxShaderStageInfo copy = src;
    copy.code_ptr = out_code.data();
    copy.code_size = out_code.size();
    out_hash = compute_rdna2_shader_hash(copy);
    return true;
}

bool try_parse_xbox_qwords(const void* ptr, XboxPsoInfo& out_info) {
    if (!ptr) return false;
    // Safely probe how many qwords are readable (up to 24 qwords = 192 bytes)
    uint32_t readable_qwords = 0;
    for (uint32_t q = 24; q >= 4; q -= 2) {
        if (com_is_mem_readable(ptr, static_cast<size_t>(q) * sizeof(uint64_t))) {
            readable_qwords = q;
            break;
        }
    }
    if (readable_qwords < 4) return false;
    return parse_xbox_pso(static_cast<const uint64_t*>(ptr), readable_qwords, out_info);
}

uint64_t hash_blend_desc(const D3D12_BLEND_DESC& b) {
    struct CompactRtBlend {
        uint8_t blend_en;
        uint8_t src_c;
        uint8_t dst_c;
        uint8_t op_c;
        uint8_t src_a;
        uint8_t dst_a;
        uint8_t op_a;
        uint8_t write_mask;
    };
    struct CompactBlend {
        uint8_t alpha_to_cov;
        uint8_t indep;
        CompactRtBlend rt[8];
    } cb{};
    cb.alpha_to_cov = b.AlphaToCoverageEnable ? 1u : 0u;
    cb.indep        = b.IndependentBlendEnable ? 1u : 0u;
    for (UINT i = 0; i < 8u; ++i) {
        const auto& s = b.RenderTarget[i];
        cb.rt[i].blend_en   = s.BlendEnable ? 1u : 0u;
        cb.rt[i].src_c      = static_cast<uint8_t>(s.SrcBlend);
        cb.rt[i].dst_c      = static_cast<uint8_t>(s.DestBlend);
        cb.rt[i].op_c       = static_cast<uint8_t>(s.BlendOp);
        cb.rt[i].src_a      = static_cast<uint8_t>(s.SrcBlendAlpha);
        cb.rt[i].dst_a      = static_cast<uint8_t>(s.DestBlendAlpha);
        cb.rt[i].op_a       = static_cast<uint8_t>(s.BlendOpAlpha);
        cb.rt[i].write_mask = static_cast<uint8_t>(s.RenderTargetWriteMask & 0xFu);
    }
    return fnv1a_bytes(&cb, sizeof(cb));
}

uint64_t hash_ds_desc(const D3D12_DEPTH_STENCIL_DESC& d) {
    struct CompactStencilOp {
        uint8_t fail;
        uint8_t depth_fail;
        uint8_t pass;
        uint8_t func;
    };
    struct CompactDs {
        uint8_t depth_en;
        uint8_t depth_write;
        uint8_t depth_func;
        uint8_t stencil_en;
        uint8_t stencil_rmask;
        uint8_t stencil_wmask;
        CompactStencilOp front;
        CompactStencilOp back;
    } cd{};
    cd.depth_en      = d.DepthEnable ? 1u : 0u;
    cd.depth_write   = static_cast<uint8_t>(d.DepthWriteMask);
    cd.depth_func    = static_cast<uint8_t>(d.DepthFunc);
    cd.stencil_en    = d.StencilEnable ? 1u : 0u;
    cd.stencil_rmask = d.StencilReadMask;
    cd.stencil_wmask = d.StencilWriteMask;
    cd.front = {
        static_cast<uint8_t>(d.FrontFace.StencilFailOp),
        static_cast<uint8_t>(d.FrontFace.StencilDepthFailOp),
        static_cast<uint8_t>(d.FrontFace.StencilPassOp),
        static_cast<uint8_t>(d.FrontFace.StencilFunc)
    };
    cd.back = {
        static_cast<uint8_t>(d.BackFace.StencilFailOp),
        static_cast<uint8_t>(d.BackFace.StencilDepthFailOp),
        static_cast<uint8_t>(d.BackFace.StencilPassOp),
        static_cast<uint8_t>(d.BackFace.StencilFunc)
    };
    return fnv1a_bytes(&cd, sizeof(cd));
}

bool looks_like_std_ds_desc(const D3D12_DEPTH_STENCIL_DESC& d) {
    if (static_cast<uint32_t>(d.DepthEnable) > 1u ||
        static_cast<uint32_t>(d.StencilEnable) > 1u) {
        return false;
    }
    if (d.DepthEnable) {
        if (static_cast<uint32_t>(d.DepthWriteMask) > 1u) return false;
        const uint32_t df = static_cast<uint32_t>(d.DepthFunc);
        if (df < 1u || df > 8u) return false;
    }
    if (d.StencilEnable) {
        auto valid_op = [](D3D12_STENCIL_OP op) {
            const uint32_t v = static_cast<uint32_t>(op);
            return v >= 1u && v <= 8u;
        };
        auto valid_fn = [](D3D12_COMPARISON_FUNC fn) {
            const uint32_t v = static_cast<uint32_t>(fn);
            return v >= 1u && v <= 8u;
        };
        if (!valid_op(d.FrontFace.StencilFailOp) ||
            !valid_op(d.FrontFace.StencilDepthFailOp) ||
            !valid_op(d.FrontFace.StencilPassOp) ||
            !valid_fn(d.FrontFace.StencilFunc) ||
            !valid_op(d.BackFace.StencilFailOp) ||
            !valid_op(d.BackFace.StencilDepthFailOp) ||
            !valid_op(d.BackFace.StencilPassOp) ||
            !valid_fn(d.BackFace.StencilFunc)) {
            return false;
        }
    }
    return true;
}

bool looks_like_std_blend_desc(const D3D12_BLEND_DESC& b) {
    if (static_cast<uint32_t>(b.AlphaToCoverageEnable) > 1u ||
        static_cast<uint32_t>(b.IndependentBlendEnable) > 1u) {
        return false;
    }
    for (UINT i = 0; i < 8u; ++i) {
        const auto& rt = b.RenderTarget[i];
        if (static_cast<uint32_t>(rt.BlendEnable) > 1u ||
            static_cast<uint32_t>(rt.LogicOpEnable) > 1u) {
            return false;
        }
        if (rt.RenderTargetWriteMask > 0xFu) return false;
        if (rt.BlendEnable) {
            if (static_cast<uint32_t>(rt.SrcBlend) < 1u || static_cast<uint32_t>(rt.SrcBlend) > 19u ||
                static_cast<uint32_t>(rt.DestBlend) < 1u || static_cast<uint32_t>(rt.DestBlend) > 19u ||
                static_cast<uint32_t>(rt.SrcBlendAlpha) < 1u || static_cast<uint32_t>(rt.SrcBlendAlpha) > 19u ||
                static_cast<uint32_t>(rt.DestBlendAlpha) < 1u || static_cast<uint32_t>(rt.DestBlendAlpha) > 19u ||
                static_cast<uint32_t>(rt.BlendOp) < 1u || static_cast<uint32_t>(rt.BlendOp) > 5u ||
                static_cast<uint32_t>(rt.BlendOpAlpha) < 1u || static_cast<uint32_t>(rt.BlendOpAlpha) > 5u) {
                return false;
            }
        }
    }
    return true;
}

D3D12_BLEND amd_blend_factor_to_d3d12(uint32_t v, bool is_alpha) {
    switch (v) {
        case 0u:  return D3D12_BLEND_ZERO;
        case 1u:  return D3D12_BLEND_ONE;
        case 2u:  return is_alpha ? D3D12_BLEND_SRC_ALPHA : D3D12_BLEND_SRC_COLOR;
        case 3u:  return is_alpha ? D3D12_BLEND_INV_SRC_ALPHA : D3D12_BLEND_INV_SRC_COLOR;
        case 4u:  return D3D12_BLEND_SRC_ALPHA;
        case 5u:  return D3D12_BLEND_INV_SRC_ALPHA;
        case 6u:  return D3D12_BLEND_DEST_ALPHA;
        case 7u:  return D3D12_BLEND_INV_DEST_ALPHA;
        case 8u:  return is_alpha ? D3D12_BLEND_DEST_ALPHA : D3D12_BLEND_DEST_COLOR;
        case 9u:  return is_alpha ? D3D12_BLEND_INV_DEST_ALPHA : D3D12_BLEND_INV_DEST_COLOR;
        case 10u: return D3D12_BLEND_SRC_ALPHA_SAT;
        case 13u: return D3D12_BLEND_BLEND_FACTOR;
        case 14u: return D3D12_BLEND_INV_BLEND_FACTOR;
        case 15u: return is_alpha ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC1_COLOR;
        case 16u: return is_alpha ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC1_COLOR;
        case 17u: return D3D12_BLEND_SRC1_ALPHA;
        case 18u: return D3D12_BLEND_INV_SRC1_ALPHA;
        case 19u: return D3D12_BLEND_BLEND_FACTOR;
        case 20u: return D3D12_BLEND_INV_BLEND_FACTOR;
        default:  return D3D12_BLEND_ONE;
    }
}

D3D12_BLEND_OP amd_blend_op_to_d3d12(uint32_t v) {
    switch (v) {
        case 0u: return D3D12_BLEND_OP_ADD;
        case 1u: return D3D12_BLEND_OP_SUBTRACT;
        case 2u: return D3D12_BLEND_OP_MIN;
        case 3u: return D3D12_BLEND_OP_MAX;
        case 4u: return D3D12_BLEND_OP_REV_SUBTRACT;
        default: return D3D12_BLEND_OP_ADD;
    }
}

// Extract D3D12_BLEND_DESC from Xbox Scarlett precompiled graphics PSO state blob (q[1]/q[2]).
// Empirically verified across 2000 live slot-57 PSOs:
//   blob+0x00: magic (0x4005D808 / 0x4005D800)
//   blob+0x78: CB_TARGET_MASK (4 bits per RT)
//   blob+0xD0..+0xEC: CB_BLEND0_CONTROL..CB_BLEND7_CONTROL (RDNA2 hardware register layout)
bool try_extract_xbox_rdna2_blend(const void* pDesc, D3D12_BLEND_DESC& out_blend, bool& out_has_blend) {
    if (!pDesc || !com_is_mem_readable(pDesc, 24u)) return false;
    const auto* qw = reinterpret_cast<const uint64_t*>(pDesc);
    const uint64_t blob_ptr = qw[1];
    const uint64_t blob_sz  = qw[2];
    if (blob_ptr < 0x10000ULL || blob_sz < 0x100u || blob_sz > 0x400u) return false;
    const auto* dw = reinterpret_cast<const uint32_t*>(blob_ptr);
    if (!com_is_mem_readable(dw, 0xF0u)) return false;
    if ((dw[0] & 0xFFFFFF00u) != 0x4005D800u) return false;

    const uint32_t cb_target_mask = dw[0x78u / 4u];
    uint32_t cb_blend[8]{};
    for (uint32_t i = 0; i < 8u; ++i) {
        cb_blend[i] = dw[(0xD0u / 4u) + i];
    }

    D3D12_BLEND_DESC b{};
    b.AlphaToCoverageEnable = FALSE;
    b.IndependentBlendEnable = FALSE;

    const uint8_t wm0 = static_cast<uint8_t>(cb_target_mask & 0xFu);
    bool indep = false;
    for (uint32_t i = 1; i < 8u; ++i) {
        const uint8_t wmi = static_cast<uint8_t>((cb_target_mask >> (i * 4u)) & 0xFu);
        if (cb_blend[i] != cb_blend[0] || (wmi != 0u && wmi != wm0)) {
            indep = true;
            break;
        }
    }
    b.IndependentBlendEnable = indep ? TRUE : FALSE;

    for (uint32_t i = 0; i < 8u; ++i) {
        const uint32_t reg = cb_blend[i];
        auto& rt = b.RenderTarget[i];
        rt.LogicOpEnable = FALSE;
        rt.LogicOp = D3D12_LOGIC_OP_NOOP;
        const uint8_t wmi = static_cast<uint8_t>((cb_target_mask >> (i * 4u)) & 0xFu);
        rt.RenderTargetWriteMask = (i == 0u || indep) ? wmi : wm0;

        if ((reg & 0x40000000u) != 0u) {
            const uint32_t src_c = (reg >> 0u) & 0x1Fu;
            const uint32_t op_c  = (reg >> 5u) & 0x07u;
            const uint32_t dst_c = (reg >> 8u) & 0x1Fu;
            const bool sep_alpha = (reg & 0x20000000u) != 0u;
            const uint32_t src_a = sep_alpha ? ((reg >> 16u) & 0x1Fu) : src_c;
            const uint32_t op_a  = sep_alpha ? ((reg >> 21u) & 0x07u) : op_c;
            const uint32_t dst_a = sep_alpha ? ((reg >> 24u) & 0x1Fu) : dst_c;

            rt.BlendEnable    = TRUE;
            rt.SrcBlend       = amd_blend_factor_to_d3d12(src_c, false);
            rt.DestBlend      = amd_blend_factor_to_d3d12(dst_c, false);
            rt.BlendOp        = amd_blend_op_to_d3d12(op_c);
            rt.SrcBlendAlpha  = amd_blend_factor_to_d3d12(src_a, true);
            rt.DestBlendAlpha = amd_blend_factor_to_d3d12(dst_a, true);
            rt.BlendOpAlpha   = amd_blend_op_to_d3d12(op_a);
        } else {
            rt.BlendEnable    = FALSE;
            rt.SrcBlend       = D3D12_BLEND_ONE;
            rt.DestBlend      = D3D12_BLEND_ZERO;
            rt.BlendOp        = D3D12_BLEND_OP_ADD;
            rt.SrcBlendAlpha  = D3D12_BLEND_ONE;
            rt.DestBlendAlpha = D3D12_BLEND_ZERO;
            rt.BlendOpAlpha   = D3D12_BLEND_OP_ADD;
        }
    }

    out_blend = b;
    out_has_blend = true;
    return true;
}

bool try_extract_std_graphics_blend_and_hint(const void* pDesc,
                                             D3D12_BLEND_DESC& out_blend,
                                             bool& out_has_blend,
                                             GraphicsRtSignature* out_hint,
                                             bool* out_has_hint,
                                             D3D12_DEPTH_STENCIL_DESC* out_ds = nullptr,
                                             bool* out_has_ds = nullptr) {
    if (!pDesc || !com_is_mem_readable(pDesc, sizeof(D3D12_GRAPHICS_PIPELINE_STATE_DESC))) {
        return false;
    }
    const auto* gd = static_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(pDesc);
    if (gd->NumRenderTargets > 8u) return false;
    if (static_cast<uint32_t>(gd->PrimitiveTopologyType) > 4u) return false;
    if (gd->SampleDesc.Count > 8u) return false;
    if (!looks_like_std_blend_desc(gd->BlendState)) return false;

    out_blend = gd->BlendState;
    out_has_blend = true;

    if (out_ds && looks_like_std_ds_desc(gd->DepthStencilState)) {
        *out_ds = gd->DepthStencilState;
        if (out_has_ds) *out_has_ds = true;
    }

    if (out_hint &&
        (gd->NumRenderTargets > 0u || Dx12PipelineManager::sanitize_dsv_format(gd->DSVFormat) != DXGI_FORMAT_UNKNOWN)) {
        out_hint->num_rtvs = static_cast<uint8_t>(gd->NumRenderTargets);
        out_hint->topo_type = static_cast<uint8_t>(gd->PrimitiveTopologyType);
        const UINT raw_sc = gd->SampleDesc.Count;
        out_hint->sample_count = (raw_sc == 2u || raw_sc == 4u || raw_sc == 8u)
            ? static_cast<uint8_t>(raw_sc) : 1u;
        for (uint8_t i = 0; i < out_hint->num_rtvs; ++i) {
            out_hint->rtv_formats[i] = Dx12PipelineManager::sanitize_rtv_format(gd->RTVFormats[i]);
        }
        out_hint->dsv_format = Dx12PipelineManager::sanitize_dsv_format(gd->DSVFormat);
        if (out_has_hint) *out_has_hint = true;
    }
    return true;
}

// Parse standard D3D12_PIPELINE_STATE_STREAM_DESC subobjects defensively
void scan_pso_stream_desc(const void* pDesc,
                          bool& out_is_compute,
                          bool& out_is_mesh,
                          std::vector<uint8_t>& vs_code, uint64_t& vs_hash,
                          std::vector<uint8_t>& ms_code, uint64_t& ms_hash,
                          std::vector<uint8_t>& ps_code, uint64_t& ps_hash,
                          std::vector<uint8_t>& cs_code, uint64_t& cs_hash,
                          GraphicsRtSignature* out_hint_rt_sig = nullptr,
                          bool* out_has_hint = nullptr,
                          D3D12_BLEND_DESC* out_blend_desc = nullptr,
                          bool* out_has_blend = nullptr,
                          D3D12_DEPTH_STENCIL_DESC* out_ds_desc = nullptr,
                          bool* out_has_ds = nullptr) {
    if (!pDesc || !com_is_mem_readable(pDesc, sizeof(D3D12_PIPELINE_STATE_STREAM_DESC))) {
        return;
    }
    const auto* sd = static_cast<const D3D12_PIPELINE_STATE_STREAM_DESC*>(pDesc);
    if (!sd->pPipelineStateSubobjectStream || sd->SizeInBytes < 16 || sd->SizeInBytes > 65536) {
        return;
    }
    if (!com_is_mem_readable(sd->pPipelineStateSubobjectStream, sd->SizeInBytes)) {
        return;
    }

    const auto* cur = static_cast<const uint8_t*>(sd->pPipelineStateSubobjectStream);
    const auto* end = cur + sd->SizeInBytes;

    while (cur + sizeof(uint64_t) <= end) {
        const auto sub_type = static_cast<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE>(
            *reinterpret_cast<const uint32_t*>(cur));
        const uint8_t* payload = cur + sizeof(void*);
        size_t advance = 0;

        auto read_bc = [&](ShaderStage st, std::vector<uint8_t>& dst, uint64_t& h) {
            if (payload + sizeof(D3D12_SHADER_BYTECODE) <= end) {
                const auto* bc = reinterpret_cast<const D3D12_SHADER_BYTECODE*>(payload);
                if (dst.empty() && bc->pShaderBytecode && bc->BytecodeLength > 0) {
                    try_extract_stage_from_bytecode(bc->pShaderBytecode, bc->BytecodeLength, st, dst, h);
                }
            }
            advance = sizeof(void*) + sizeof(D3D12_SHADER_BYTECODE);
        };

        switch (sub_type) {
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
                advance = sizeof(void*) + sizeof(void*);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
                read_bc(ShaderStage::Vertex, vs_code, vs_hash);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
                read_bc(ShaderStage::Pixel, ps_code, ps_hash);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
                out_is_compute = true;
                read_bc(ShaderStage::Compute, cs_code, cs_hash);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
                advance = sizeof(void*) + sizeof(D3D12_SHADER_BYTECODE);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
                out_is_mesh = true;
                advance = sizeof(void*) + sizeof(D3D12_SHADER_BYTECODE);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
                out_is_mesh = true;
                read_bc(ShaderStage::Mesh, ms_code, ms_hash);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
                advance = sizeof(void*) + sizeof(D3D12_STREAM_OUTPUT_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
                if (out_blend_desc && cur + 4u + sizeof(D3D12_BLEND_DESC) <= end) {
                    std::memcpy(out_blend_desc, cur + 4u, sizeof(D3D12_BLEND_DESC));
                    if (out_has_blend) *out_has_blend = true;
                }
                advance = 4u + sizeof(D3D12_BLEND_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
                if (out_hint_rt_sig && cur + 8u <= end) {
                    const DXGI_FORMAT dfmt = Dx12PipelineManager::sanitize_dsv_format(
                        *reinterpret_cast<const DXGI_FORMAT*>(cur + 4u));
                    if (dfmt != DXGI_FORMAT_UNKNOWN) {
                        out_hint_rt_sig->dsv_format = dfmt;
                        if (out_has_hint) *out_has_hint = true;
                    }
                }
                advance = sizeof(uint64_t);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
                if (out_hint_rt_sig && cur + 8u <= end) {
                    const uint32_t tt = *reinterpret_cast<const uint32_t*>(cur + 4u);
                    if (tt <= 4u) out_hint_rt_sig->topo_type = static_cast<uint8_t>(tt);
                }
                advance = sizeof(uint64_t);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:
                advance = sizeof(uint64_t);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:
                advance = 4u + sizeof(D3D12_RASTERIZER_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
                if (out_ds_desc && cur + 4u + sizeof(D3D12_DEPTH_STENCIL_DESC) <= end) {
                    std::memcpy(out_ds_desc, cur + 4u, sizeof(D3D12_DEPTH_STENCIL_DESC));
                    if (out_has_ds) *out_has_ds = true;
                }
                advance = 4u + sizeof(D3D12_DEPTH_STENCIL_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
                if (out_ds_desc && cur + 4u + sizeof(D3D12_DEPTH_STENCIL_DESC1) <= end) {
                    const auto* ds1 = reinterpret_cast<const D3D12_DEPTH_STENCIL_DESC1*>(cur + 4u);
                    out_ds_desc->DepthEnable      = ds1->DepthEnable;
                    out_ds_desc->DepthWriteMask   = ds1->DepthWriteMask;
                    out_ds_desc->DepthFunc        = ds1->DepthFunc;
                    out_ds_desc->StencilEnable    = ds1->StencilEnable;
                    out_ds_desc->StencilReadMask  = ds1->StencilReadMask;
                    out_ds_desc->StencilWriteMask = ds1->StencilWriteMask;
                    out_ds_desc->FrontFace        = ds1->FrontFace;
                    out_ds_desc->BackFace         = ds1->BackFace;
                    if (out_has_ds) *out_has_ds = true;
                }
                advance = 4u + sizeof(D3D12_DEPTH_STENCIL_DESC1);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
                advance = sizeof(void*) + sizeof(D3D12_VIEW_INSTANCING_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
                advance = sizeof(void*) + sizeof(D3D12_INPUT_LAYOUT_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
                if (out_hint_rt_sig && cur + 4u + sizeof(D3D12_RT_FORMAT_ARRAY) <= end) {
                    const auto* rta = reinterpret_cast<const D3D12_RT_FORMAT_ARRAY*>(cur + 4u);
                    if (rta->NumRenderTargets <= 8u && rta->NumRenderTargets > 0u) {
                        out_hint_rt_sig->num_rtvs = static_cast<uint8_t>(rta->NumRenderTargets);
                        for (uint8_t i = 0; i < out_hint_rt_sig->num_rtvs; ++i) {
                            out_hint_rt_sig->rtv_formats[i] =
                                Dx12PipelineManager::sanitize_rtv_format(rta->RTFormats[i]);
                        }
                        if (out_has_hint) *out_has_hint = true;
                    }
                }
                advance = 4u + sizeof(D3D12_RT_FORMAT_ARRAY);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
                if (out_hint_rt_sig && cur + 4u + sizeof(DXGI_SAMPLE_DESC) <= end) {
                    const auto* sdsc = reinterpret_cast<const DXGI_SAMPLE_DESC*>(cur + 4u);
                    const UINT raw_sc = sdsc->Count;
                    out_hint_rt_sig->sample_count = (raw_sc == 2u || raw_sc == 4u || raw_sc == 8u)
                        ? static_cast<uint8_t>(raw_sc) : 1u;
                }
                advance = 4u + sizeof(DXGI_SAMPLE_DESC);
                break;
            case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
                advance = sizeof(void*) + sizeof(D3D12_CACHED_PIPELINE_STATE);
                break;
            default:
                return; // Unknown or Xbox-specific subobject: stop cleanly
        }
        advance = (advance + 7u) & ~size_t(7u);
        if (advance == 0 || cur + advance > end) break;
        cur += advance;
    }
}

uint8_t compute_vs_param_count(const std::vector<uint8_t>& code) {
    if (code.empty()) return 0u;
    XboxShaderStageInfo info{};
    info.stage = ShaderStage::Vertex;
    info.code_ptr = code.data();
    info.code_size = code.size();
    info.prologue_bytes = detect_xbox_shader_prologue(code.data(), code.size());
    Rdna2DecodedProgram decoded{};
    if (!decode_rdna2_shader(info, decoded)) return 0u;
    uint32_t max_param = 0u;
    for (uint32_t i = 0; i < 16u; ++i) {
        if ((decoded.param_export_mask & (1u << i)) != 0u) {
            max_param = i + 1u;
        }
    }
    return static_cast<uint8_t>(max_param);
}

} // namespace

uint64_t GraphicsRtSignature::hash() const {
    return fnv1a_bytes(this, sizeof(*this));
}

bool GraphicsRtSignature::operator==(const GraphicsRtSignature& o) const {
    return std::memcmp(this, &o, sizeof(*this)) == 0;
}

DXGI_FORMAT Dx12PipelineManager::sanitize_rtv_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:    return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R32G32B32A32_UINT:     return DXGI_FORMAT_R32G32B32A32_UINT;
        case DXGI_FORMAT_R32G32B32A32_SINT:     return DXGI_FORMAT_R32G32B32A32_SINT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:    return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_UNORM:    return DXGI_FORMAT_R16G16B16A16_UNORM;
        case DXGI_FORMAT_R16G16B16A16_UINT:     return DXGI_FORMAT_R16G16B16A16_UINT;
        case DXGI_FORMAT_R16G16B16A16_SNORM:    return DXGI_FORMAT_R16G16B16A16_SNORM;
        case DXGI_FORMAT_R16G16B16A16_SINT:     return DXGI_FORMAT_R16G16B16A16_SINT;
        case DXGI_FORMAT_R32G32_TYPELESS:
        case DXGI_FORMAT_R32G32_FLOAT:          return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R32G32_UINT:           return DXGI_FORMAT_R32G32_UINT;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_UNORM:     return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R10G10B10A2_UINT:      return DXGI_FORMAT_R10G10B10A2_UINT;
        case DXGI_FORMAT_R11G11B10_FLOAT:       return DXGI_FORMAT_R11G11B10_FLOAT;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM:        return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:   return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        case DXGI_FORMAT_R8G8B8A8_UINT:         return DXGI_FORMAT_R8G8B8A8_UINT;
        case DXGI_FORMAT_R8G8B8A8_SNORM:        return DXGI_FORMAT_R8G8B8A8_SNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM:        return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:   return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        case DXGI_FORMAT_R16G16_TYPELESS:
        case DXGI_FORMAT_R16G16_FLOAT:          return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R16G16_UNORM:          return DXGI_FORMAT_R16G16_UNORM;
        case DXGI_FORMAT_R16G16_SNORM:          return DXGI_FORMAT_R16G16_SNORM;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_R32_FLOAT:             return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R32_UINT:              return DXGI_FORMAT_R32_UINT;
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R8G8_UNORM:            return DXGI_FORMAT_R8G8_UNORM;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R16_FLOAT:             return DXGI_FORMAT_R16_FLOAT;
        case DXGI_FORMAT_R16_UNORM:             return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_R8_UNORM:              return DXGI_FORMAT_R8_UNORM;
        case DXGI_FORMAT_R8_UINT:               return DXGI_FORMAT_R8_UINT;
        default:                                return DXGI_FORMAT_UNKNOWN;
    }
}

DXGI_FORMAT Dx12PipelineManager::sanitize_dsv_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT:            return DXGI_FORMAT_D32_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:    return DXGI_FORMAT_D24_UNORM_S8_UINT;
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_D16_UNORM:            return DXGI_FORMAT_D16_UNORM;
        default:                               return DXGI_FORMAT_UNKNOWN;
    }
}

Dx12PipelineManager& Dx12PipelineManager::instance() {
    static Dx12PipelineManager inst;
    return inst;
}

bool Dx12PipelineManager::initialize(const std::filesystem::path& cache_dir) {
    if (initialized_.load(std::memory_order_acquire)) return true;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) {
        spdlog::error("[Dx12Pipeline] Cannot initialize without a valid Dx12Context");
        return false;
    }

    if (cache_dir.empty()) {
        HMODULE self_mod = nullptr;
        wchar_t mod_path[MAX_PATH * 2]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&Dx12PipelineManager::instance),
                               &self_mod) &&
            self_mod &&
            GetModuleFileNameW(self_mod, mod_path, static_cast<DWORD>(std::size(mod_path))) > 0) {
            cache_dir_ = std::filesystem::path(mod_path).parent_path() / "cache";
        } else {
            cache_dir_ = std::filesystem::path("cache");
        }
    } else {
        cache_dir_ = cache_dir;
    }
    std::error_code ec;
    std::filesystem::create_directories(cache_dir_, ec);
    library_path_     = cache_dir_ / "dx12_pipeline_library.bin";
    library_abi_path_ = cache_dir_ / "dx12_pipeline_library.abi";

    // Initialize DXIL translator (RDNA2 -> IR -> HLSL SM 6.6 -> DXIL + dxil.dll signing)
    auto& translator = mendoza::shader::DxilTranslator::instance();
    if (!translator.initialize(cache_dir_ / "dxil", kMaxAsyncWorkers)) {
        spdlog::error("[Dx12Pipeline] DxilTranslator::initialize failed");
        return false;
    }

    // Prepare signed SM 6.6 fallback shaders upfront so draws never stall on DXC
    const bool fb_vs = translator.get_fallback_stage(ShaderStage::Vertex, fallback_vs_dxil_);
    const bool fb_ms = translator.get_fallback_stage(ShaderStage::Mesh, fallback_ms_dxil_);
    const bool fb_ps = translator.get_fallback_stage(ShaderStage::Pixel, fallback_ps_dxil_);
    const bool fb_cs = translator.get_fallback_stage(ShaderStage::Compute, fallback_cs_dxil_);
    if (!fb_vs || !fb_ms || !fb_ps || !fb_cs) {
        spdlog::warn("[Dx12Pipeline] Fallback DXIL generation incomplete (vs={}, ms={}, ps={}, cs={})",
                     fb_vs, fb_ms, fb_ps, fb_cs);
    }

    load_pipeline_library();
    seed_completed_stages_from_disk();

    // Launch bounded async DXIL compilation workers with 8 MB stack reservation so
    // dxcompiler.dll never overflows the 1 MB default Windows thread stack on mega-shaders.
    stop_workers_ = false;
    workers_.reserve(kMaxAsyncWorkers);
    constexpr SIZE_T kWorkerStackBytes = 8u * 1024u * 1024u;
    for (uint32_t i = 0; i < kMaxAsyncWorkers; ++i) {
        worker_ctxs_[i].self       = this;
        worker_ctxs_[i].worker_idx = i;
        HANDLE h = CreateThread(nullptr,
                                kWorkerStackBytes,
                                &Dx12PipelineManager::worker_thread_proc,
                                &worker_ctxs_[i],
                                STACK_SIZE_PARAM_IS_A_RESERVATION,
                                nullptr);
        if (h) {
            workers_.push_back(h);
        } else {
            spdlog::error("[Dx12Pipeline] CreateThread failed for worker {} (err={})", i, GetLastError());
        }
    }

    initialized_.store(true, std::memory_order_release);
    spdlog::info("[Dx12Pipeline] Initialized (workers={}, stack=8MB, pipeline_lib={}, mesh_tier={}, fallback_bytes=[VS:{}, MS:{}, PS:{}, CS:{}])",
                 workers_.size(),
                 library_loaded_ ? "loaded" : "fresh",
                 static_cast<uint32_t>(ctx.mesh_shader_tier),
                 fallback_vs_dxil_.size(), fallback_ms_dxil_.size(),
                 fallback_ps_dxil_.size(), fallback_cs_dxil_.size());
    return true;
}

void Dx12PipelineManager::shutdown() {
    if (!initialized_.exchange(false, std::memory_order_acq_rel)) return;

    {
        std::lock_guard lk(queue_mtx_);
        stop_workers_ = true;
        priority_jobs_.clear();
        jobs_.clear();
        variant_jobs_.clear();
        completed_stage_hashes_.clear();
        job_demand_.clear();
        queue_inflight_stages_.clear();
        mega_slots_active_ = 0u;
        ++queue_epoch_;
    }
    queue_cv_.notify_all();
    if (!workers_.empty()) {
        WaitForMultipleObjects(static_cast<DWORD>(workers_.size()), workers_.data(), TRUE, 15000);
        for (HANDLE h : workers_) {
            if (h) CloseHandle(h);
        }
    }
    workers_.clear();

    Dx12ContextManager::instance().wait_for_gpu_idle();

    save_pipeline_library();

    {
        std::lock_guard lk(pso_mtx_);
        for (auto& [k, rec] : records_) {
            if (rec.compute_pso) {
                rec.compute_pso->Release();
                rec.compute_pso = nullptr;
            }
            for (auto& [vh, pso] : rec.gfx_variants) {
                if (pso) pso->Release();
            }
            rec.gfx_variants.clear();
        }
        records_.clear();
        raw_stage_code_.clear();
        eager_gfx_cs_enqueued_.store(0, std::memory_order_relaxed);
        eager_mesh_enqueued_.store(0, std::memory_order_relaxed);
        cached_eager_enqueued_.store(0, std::memory_order_relaxed);
        for (auto& [vh, pso] : fallback_gfx_) {
            if (pso) pso->Release();
        }
        fallback_gfx_.clear();
        for (auto& [vh, pso] : fallback_mesh_) {
            if (pso) pso->Release();
        }
        fallback_mesh_.clear();
        if (fallback_cs_) {
            fallback_cs_->Release();
            fallback_cs_ = nullptr;
        }
    }

    {
        std::lock_guard lk(rectlist_gs_mtx_);
        rectlist_gs_cache_.clear();
    }

    {
        std::lock_guard lk(stage_mtx_);
        in_flight_stage_hashes_.clear();
    }
    stage_cv_.notify_all();

    {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_) {
            pipeline_lib_->Release();
            pipeline_lib_ = nullptr;
        }
        library_blob_.clear();
        library_loaded_ = false;
        library_dirty_ = false;
    }

    mendoza::shader::DxilTranslator::instance().shutdown();

    const auto st = stats();
    spdlog::info("[Dx12Pipeline] Shutdown complete (registered={}, gfx_ready={}, cs_ready={}, mesh_ready={}, mesh_stub={}, lib_hits={}, lib_stores={}, fallbacks={})",
                 st.pso_registered, st.pso_gfx_ready, st.pso_cs_ready, st.pso_mesh_ready,
                 st.pso_mesh_stubbed, st.library_hits, st.library_stores, st.fallback_uses);
}

PsoRegistrationResult Dx12PipelineManager::commit_stage_registration(bool is_compute,
                                                                     bool is_mesh,
                                                                     const StagePayload& vs,
                                                                     const StagePayload& ms,
                                                                     const StagePayload& ps,
                                                                     const StagePayload& cs,
                                                                     const GraphicsRtSignature* hint_rt_sig,
                                                                     const D3D12_BLEND_DESC* guest_blend,
                                                                     const D3D12_DEPTH_STENCIL_DESC* guest_ds) {
    PsoRegistrationResult res{};
    res.is_compute = is_compute;
    res.is_mesh    = is_mesh;
    res.vs_hash    = vs.hash;
    res.ms_hash    = ms.hash;
    res.ps_hash    = ps.hash;
    res.cs_hash    = cs.hash;

    const bool has_code = is_compute
        ? !cs.rdna2_code.empty()
        : (is_mesh
            ? (!ms.rdna2_code.empty() || !ps.rdna2_code.empty())
            : (!vs.rdna2_code.empty() || !ps.rdna2_code.empty()));
    if (!has_code) {
        if (is_mesh) {
            pso_mesh_stubbed_.fetch_add(1, std::memory_order_relaxed);
            uint64_t key_data[3] = { 0x4D455348ULL, ms.hash, ps.hash };
            res.key = fnv1a_bytes(key_data, sizeof(key_data));
        }
        return res;
    }

    const bool use_blend = (!is_compute && guest_blend != nullptr);
    const bool use_ds    = (!is_compute && guest_ds != nullptr);
    const uint64_t blend_h = use_blend ? hash_blend_desc(*guest_blend) : 0ULL;
    const uint64_t ds_h    = use_ds ? hash_ds_desc(*guest_ds) : 0ULL;
    uint64_t key_data[7] = {
        is_compute ? 1ULL : (is_mesh ? 2ULL : 0ULL),
        vs.hash,
        ms.hash,
        ps.hash,
        cs.hash,
        blend_h,
        ds_h
    };
    const uint64_t pso_key = fnv1a_bytes(key_data, sizeof(key_data));
    res.key = pso_key;

    bool should_enqueue = false;
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end()) {
            // Cache deduplicated raw RDNA2 payloads by hash so deferred PSOs can compile on demand
            // without duplicating ~11k Mesh shader bytecodes into the worker queue during boot.
            auto store_raw = [&](const StagePayload& sp) {
                if (sp.hash != 0u && !sp.rdna2_code.empty()) {
                    raw_stage_code_.try_emplace(sp.hash, sp.rdna2_code);
                }
            };
            store_raw(vs);
            store_raw(ms);
            store_raw(ps);
            store_raw(cs);

            PsoRecord rec{};
            rec.key        = pso_key;
            rec.is_compute = is_compute;
            rec.is_mesh    = is_mesh;
            rec.vs_hash    = vs.hash;
            rec.ms_hash    = ms.hash;
            rec.ps_hash    = ps.hash;
            rec.cs_hash    = cs.hash;
            rec.vs_bytes   = static_cast<uint32_t>(vs.rdna2_code.size());
            rec.ms_bytes   = static_cast<uint32_t>(ms.rdna2_code.size());
            rec.ps_bytes   = static_cast<uint32_t>(ps.rdna2_code.size());
            rec.cs_bytes   = static_cast<uint32_t>(cs.rdna2_code.size());
            rec.enqueued   = false;
            if (hint_rt_sig && (hint_rt_sig->num_rtvs > 0 ||
                                hint_rt_sig->dsv_format != DXGI_FORMAT_UNKNOWN ||
                                hint_rt_sig->is_rectlist != 0)) {
                rec.has_hint_rt_sig = true;
                rec.hint_rt_sig     = *hint_rt_sig;
            }
            if (use_blend) {
                rec.has_blend_desc   = true;
                rec.guest_blend_desc = *guest_blend;
            }
            if (use_ds) {
                rec.has_ds_desc   = true;
                rec.guest_ds_desc = *guest_ds;
            }
            records_.emplace(pso_key, std::move(rec));
            pso_registered_.fetch_add(1, std::memory_order_relaxed);

            if (is_mesh) {
                const size_t total_sz = ms.rdna2_code.size() + ps.rdna2_code.size();
                if (total_sz <= kMaxEagerMeshCodeBytes &&
                    eager_mesh_enqueued_.load(std::memory_order_relaxed) < kMaxEagerMeshJobs) {
                    eager_mesh_enqueued_.fetch_add(1, std::memory_order_relaxed);
                    should_enqueue = true;
                }
            } else {
                const size_t total_sz = vs.rdna2_code.size() + ps.rdna2_code.size() + cs.rdna2_code.size();
                if (total_sz <= kMaxEagerGfxCsCodeBytes &&
                    eager_gfx_cs_enqueued_.load(std::memory_order_relaxed) < kMaxEagerGfxCsJobs) {
                    eager_gfx_cs_enqueued_.fetch_add(1, std::memory_order_relaxed);
                    should_enqueue = true;
                }
            }
        }
    }

    // R2d: O(1) disk-cache classification — if all stages of this PSO are already cached
    // on disk (cost == 0), enqueue eagerly for the isolated Fast-Path workers without
    // consuming cold eager quotas.
    bool all_stages_cached_on_disk = false;
    if (initialized_.load(std::memory_order_acquire)) {
        std::lock_guard lk(queue_mtx_);
        const size_t rem =
            pending_stage_cost(1u, vs.hash, vs.rdna2_code.size(), completed_stage_hashes_) +
            pending_stage_cost(4u, ms.hash, ms.rdna2_code.size(), completed_stage_hashes_) +
            pending_stage_cost(2u, ps.hash, ps.rdna2_code.size(), completed_stage_hashes_) +
            pending_stage_cost(3u, cs.hash, cs.rdna2_code.size(), completed_stage_hashes_);
        all_stages_cached_on_disk = (rem == 0u);
    }
    if (!should_enqueue && all_stages_cached_on_disk &&
        cached_eager_enqueued_.load(std::memory_order_relaxed) < kMaxCachedEagerJobs) {
        bool not_yet_enqueued = false;
        {
            std::lock_guard lk(pso_mtx_);
            auto it = records_.find(pso_key);
            if (it != records_.end() && !it->second.enqueued && !it->second.dxil_ready && !it->second.dxil_failed) {
                not_yet_enqueued = true;
            }
        }
        if (not_yet_enqueued) {
            cached_eager_enqueued_.fetch_add(1, std::memory_order_relaxed);
            should_enqueue = true;
        }
    }

    if (should_enqueue && initialized_.load(std::memory_order_acquire)) {
        bool pushed = false;
        {
            std::lock_guard lk(queue_mtx_);
            if (jobs_.size() < kMaxPendingJobs) {
                CompileJob job{};
                job.pso_key    = pso_key;
                job.is_compute = is_compute;
                job.is_mesh    = is_mesh;
                if (hint_rt_sig && (hint_rt_sig->num_rtvs > 0 ||
                                    hint_rt_sig->dsv_format != DXGI_FORMAT_UNKNOWN ||
                                    hint_rt_sig->is_rectlist != 0)) {
                    job.has_hint_rt_sig = true;
                    job.hint_rt_sig     = *hint_rt_sig;
                }
                if (use_blend) {
                    job.has_blend_desc   = true;
                    job.guest_blend_desc = *guest_blend;
                }
                if (use_ds) {
                    job.has_ds_desc   = true;
                    job.guest_ds_desc = *guest_ds;
                }
                job.vs         = vs;
                job.ms         = ms;
                job.ps         = ps;
                job.cs         = cs;
                jobs_.push_back(std::move(job));
                pso_compiling_.fetch_add(1, std::memory_order_relaxed);
                pushed = true;
            }
        }
        if (pushed) {
            {
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(pso_key);
                if (it != records_.end()) it->second.enqueued = true;
            }
            queue_cv_.notify_one();
        }
    }

    return res;
}

PsoRegistrationResult Dx12PipelineManager::register_graphics_pso(const void* pDesc,
                                                                 bool is_stream_desc) {
    if (!pDesc) return {};

    StagePayload vs{}, ms{}, ps{}, cs{};
    vs.stage_kind = 1;
    ps.stage_kind = 2;
    cs.stage_kind = 3;
    ms.stage_kind = 4;
    bool is_compute = false;
    bool is_mesh    = false;

    // 1) When invoked from a stream-desc slot (CreatePipelineState), parse the
    //    D3D12_PIPELINE_STATE_STREAM_DESC first so try_parse_xbox_qwords does not
    //    accidentally scan adjacent stack memory and skip SUBOBJECT_TYPE_BLEND / RT formats.
    if (is_stream_desc) {
        GraphicsRtSignature hint_sig{};
        bool has_hint = false;
        D3D12_BLEND_DESC blend_desc{};
        bool has_blend = false;
        D3D12_DEPTH_STENCIL_DESC ds_desc{};
        bool has_ds = false;
        scan_pso_stream_desc(pDesc, is_compute, is_mesh,
                             vs.rdna2_code, vs.hash,
                             ms.rdna2_code, ms.hash,
                             ps.rdna2_code, ps.hash,
                             cs.rdna2_code, cs.hash,
                             &hint_sig, &has_hint,
                             &blend_desc, &has_blend,
                             &ds_desc, &has_ds);
        if (!ms.rdna2_code.empty()) is_mesh = true;
        const bool stream_has_code =
            !vs.rdna2_code.empty() || !ms.rdna2_code.empty() ||
            !ps.rdna2_code.empty() || !cs.rdna2_code.empty();
        if (stream_has_code) {
            const auto res = commit_stage_registration(is_compute, is_mesh, vs, ms, ps, cs,
                                                       has_hint ? &hint_sig : nullptr,
                                                       has_blend ? &blend_desc : nullptr,
                                                       has_ds ? &ds_desc : nullptr);
            return res;
        }
    }

    // 2) Try native Xbox Scarlett qword descriptor
    XboxPsoInfo xinfo{};
    if (try_parse_xbox_qwords(pDesc, xinfo)) {
        is_compute = xinfo.is_compute;
        is_mesh    = xinfo.is_mesh;
        safe_copy_xbox_stage(xinfo.vs, vs.rdna2_code, vs.hash);
        safe_copy_xbox_stage(xinfo.ms, ms.rdna2_code, ms.hash);
        safe_copy_xbox_stage(xinfo.ps, ps.rdna2_code, ps.hash);
        safe_copy_xbox_stage(xinfo.cs, cs.rdna2_code, cs.hash);
        if (!ms.rdna2_code.empty()) is_mesh = true;
        GraphicsRtSignature hint_sig{};
        bool has_hint = false;
        D3D12_BLEND_DESC blend_desc{};
        bool has_blend = false;
        D3D12_DEPTH_STENCIL_DESC ds_desc{};
        bool has_ds = false;
        if (!is_compute) {
            if (xinfo.is_rectlist_vs) {
                hint_sig.is_rectlist = 1;
                has_hint = true;
            }
            if (!try_extract_xbox_rdna2_blend(pDesc, blend_desc, has_blend) && !is_stream_desc) {
                try_extract_std_graphics_blend_and_hint(pDesc, blend_desc, has_blend, &hint_sig, &has_hint, &ds_desc, &has_ds);
            }
        }
        const auto res = commit_stage_registration(is_compute, is_mesh, vs, ms, ps, cs,
                                                   has_hint ? &hint_sig : nullptr,
                                                   has_blend ? &blend_desc : nullptr,
                                                   has_ds ? &ds_desc : nullptr);
        return res;
    }

    // 3) Standard D3D12_GRAPHICS_PIPELINE_STATE_DESC
    GraphicsRtSignature hint_sig{};
    bool has_hint = false;
    D3D12_BLEND_DESC blend_desc{};
    bool has_blend = false;
    D3D12_DEPTH_STENCIL_DESC ds_desc{};
    bool has_ds = false;
    if (com_is_mem_readable(pDesc, sizeof(D3D12_GRAPHICS_PIPELINE_STATE_DESC))) {
        const auto* gd = static_cast<const D3D12_GRAPHICS_PIPELINE_STATE_DESC*>(pDesc);
        if (gd->VS.pShaderBytecode && gd->VS.BytecodeLength > 0) {
            try_extract_stage_from_bytecode(gd->VS.pShaderBytecode, gd->VS.BytecodeLength,
                                            ShaderStage::Vertex, vs.rdna2_code, vs.hash);
        }
        if (gd->PS.pShaderBytecode && gd->PS.BytecodeLength > 0) {
            try_extract_stage_from_bytecode(gd->PS.pShaderBytecode, gd->PS.BytecodeLength,
                                            ShaderStage::Pixel, ps.rdna2_code, ps.hash);
        }
        blend_desc = gd->BlendState;
        has_blend = true;
        if (looks_like_std_ds_desc(gd->DepthStencilState)) {
            ds_desc = gd->DepthStencilState;
            has_ds = true;
        }
        if (gd->NumRenderTargets <= 8u &&
            (gd->NumRenderTargets > 0u || sanitize_dsv_format(gd->DSVFormat) != DXGI_FORMAT_UNKNOWN)) {
            hint_sig.num_rtvs = static_cast<uint8_t>(gd->NumRenderTargets);
            hint_sig.topo_type = static_cast<uint8_t>(gd->PrimitiveTopologyType);
            const UINT raw_sc = gd->SampleDesc.Count;
            hint_sig.sample_count = (raw_sc == 2u || raw_sc == 4u || raw_sc == 8u)
                ? static_cast<uint8_t>(raw_sc) : 1u;
            for (uint8_t i = 0; i < hint_sig.num_rtvs; ++i) {
                hint_sig.rtv_formats[i] = sanitize_rtv_format(gd->RTVFormats[i]);
            }
            hint_sig.dsv_format = sanitize_dsv_format(gd->DSVFormat);
            has_hint = true;
        }
    }

    {
        const auto res = commit_stage_registration(false, false, vs, ms, ps, cs,
                                                   has_hint ? &hint_sig : nullptr,
                                                   has_blend ? &blend_desc : nullptr,
                                                   has_ds ? &ds_desc : nullptr);
        return res;
    }
}

PsoRegistrationResult Dx12PipelineManager::register_xbox_pso_x(uint64_t a1, uint64_t a2,
                                                               uint64_t a3, uint64_t a4) {
    const uint64_t candidates[4] = { a1, a2, a3, a4 };
    for (uint64_t cand : candidates) {
        if (cand < 0x10000ULL) continue;
        XboxPsoInfo xinfo{};
        if (try_parse_xbox_qwords(reinterpret_cast<const void*>(cand), xinfo)) {
            StagePayload vs{}, ms{}, ps{}, cs{};
            vs.stage_kind = 1;
            ps.stage_kind = 2;
            cs.stage_kind = 3;
            ms.stage_kind = 4;
            safe_copy_xbox_stage(xinfo.vs, vs.rdna2_code, vs.hash);
            safe_copy_xbox_stage(xinfo.ms, ms.rdna2_code, ms.hash);
            safe_copy_xbox_stage(xinfo.ps, ps.rdna2_code, ps.hash);
            safe_copy_xbox_stage(xinfo.cs, cs.rdna2_code, cs.hash);
            const bool is_mesh = xinfo.is_mesh || !ms.rdna2_code.empty();
            GraphicsRtSignature hint_sig{};
            bool has_hint = false;
            D3D12_BLEND_DESC blend_desc{};
            bool has_blend = false;
            D3D12_DEPTH_STENCIL_DESC ds_desc{};
            bool has_ds = false;
            if (!xinfo.is_compute) {
                if (xinfo.is_rectlist_vs) {
                    hint_sig.is_rectlist = 1;
                    has_hint = true;
                }
                if (!try_extract_xbox_rdna2_blend(reinterpret_cast<const void*>(cand), blend_desc, has_blend)) {
                    try_extract_std_graphics_blend_and_hint(reinterpret_cast<const void*>(cand),
                                                            blend_desc, has_blend, &hint_sig, &has_hint,
                                                            &ds_desc, &has_ds);
                }
            }
            const auto res = commit_stage_registration(xinfo.is_compute, is_mesh, vs, ms, ps, cs,
                                                       has_hint ? &hint_sig : nullptr,
                                                       has_blend ? &blend_desc : nullptr,
                                                       has_ds ? &ds_desc : nullptr);
            return res;
        }
    }
    return {};
}

PsoRegistrationResult Dx12PipelineManager::register_compute_pso(const void* pDesc) {
    if (!pDesc) return {};

    StagePayload vs{}, ms{}, ps{}, cs{};
    cs.stage_kind = 3;

    XboxPsoInfo xinfo{};
    if (try_parse_xbox_qwords(pDesc, xinfo)) {
        if (xinfo.cs.code_ptr) {
            safe_copy_xbox_stage(xinfo.cs, cs.rdna2_code, cs.hash);
            const auto res = commit_stage_registration(true, false, vs, ms, ps, cs);
            return res;
        }
        // R2d Bloque 2: general rule — if CreateComputePSO received an Xbox native descriptor
        // whose single executable stage was classified as VS (no MS/PS/CS), promote it to Compute.
        if (xinfo.vs.code_ptr && !xinfo.ms.code_ptr && !xinfo.ps.code_ptr) {
            XboxShaderStageInfo promoted = xinfo.vs;
            promoted.stage = ShaderStage::Compute;
            safe_copy_xbox_stage(promoted, cs.rdna2_code, cs.hash);
            if (!cs.rdna2_code.empty() && cs.hash != 0u) {
                promoted_compute_psos_.fetch_add(1, std::memory_order_relaxed);
                const auto res = commit_stage_registration(true, false, vs, ms, ps, cs);
                return res;
            }
        }
    }

    if (com_is_mem_readable(pDesc, sizeof(D3D12_COMPUTE_PIPELINE_STATE_DESC))) {
        const auto* cd = static_cast<const D3D12_COMPUTE_PIPELINE_STATE_DESC*>(pDesc);
        if (cd->CS.pShaderBytecode && cd->CS.BytecodeLength > 0) {
            try_extract_stage_from_bytecode(cd->CS.pShaderBytecode, cd->CS.BytecodeLength,
                                            ShaderStage::Compute, cs.rdna2_code, cs.hash);
        }
    }
    {
        const auto res = commit_stage_registration(true, false, vs, ms, ps, cs);
        return res;
    }
}

DWORD WINAPI Dx12PipelineManager::worker_thread_proc(LPVOID param) {
    auto* ctx = static_cast<WorkerStartCtx*>(param);
    if (ctx && ctx->self) {
        ctx->self->worker_loop(ctx->worker_idx);
    }
    return 0;
}

void Dx12PipelineManager::notify_frame_present(uint64_t frame, bool bink_active) {
    current_present_frame_.store(frame, std::memory_order_release);
    const bool prev_bink = last_present_bink_.exchange(bink_active, std::memory_order_acq_rel);
    if (prev_bink && !bink_active) {
        // Bink2 4K finished: wake both workers and flush dirty pipeline library off-thread.
        if (dirty_stores_pending_.load(std::memory_order_relaxed) > 0) {
            async_flush_requested_.store(true, std::memory_order_release);
        }
        queue_cv_.notify_all();
        return;
    }
    if (!bink_active && (frame % 300u) == 0u &&
        dirty_stores_pending_.load(std::memory_order_relaxed) > 0) {
        async_flush_requested_.store(true, std::memory_order_release);
        queue_cv_.notify_one();
    }
}

void Dx12PipelineManager::worker_loop(uint32_t worker_idx) {
    // R2d Bloque 1 — Strict Fast-Path Isolation:
    //   Workers 0..1 (Fast-Path): EXCLUSIVELY drain variant_jobs_ and jobs with cost == 0
    //     (all stages already cached on disk/RAM). NEVER steal cold DXC jobs (cost > 0),
    //     so cached Compute/Graphics/Mesh PSOs materialize in <1 ms even during 42s DXC compiles.
    //   Workers 2..5 (Cold DXC pool): drain active-demand cold compiles (cost > 0) with
    //     mega-shader isolation and pass_priority + active_hits ranking.
    const bool is_fast_path_worker = (worker_idx < kFastPathWorkerCount);
    SetThreadPriority(GetCurrentThread(),
                      is_fast_path_worker ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_LOWEST);

    auto last_flush_tp = std::chrono::steady_clock::now();

    while (true) {
        const bool bink_busy = mendoza::bink::is_bink_video_active();
        if (bink_busy) {
            std::unique_lock lk(queue_mtx_);
            queue_cv_.wait_for(lk, std::chrono::milliseconds(50), [&] {
                return stop_workers_ || !mendoza::bink::is_bink_video_active();
            });
            if (stop_workers_) break;
            continue;
        }

        // Perform asynchronous pipeline library serialization on worker 0 outside PresentX.
        if (worker_idx == 0u && !bink_busy) {
            const uint64_t dirty = dirty_stores_pending_.load(std::memory_order_relaxed);
            const auto now = std::chrono::steady_clock::now();
            const bool periodic_due =
                (dirty >= 512u) ||
                (dirty > 0u && (now - last_flush_tp) >= std::chrono::seconds(25));
            if (dirty > 0u && (async_flush_requested_.exchange(false, std::memory_order_acq_rel) || periodic_due)) {
                save_pipeline_library();
                last_flush_tp = std::chrono::steady_clock::now();
            }
        }

        CompileJob job{};
        struct PendingVariant { uint64_t pso_key = 0; GraphicsRtSignature rt_sig{}; bool is_compute = false; bool active = false; };
        PendingVariant vjob{};
        bool acquired_mega_slot = false;
        bool picked_fast_path = false;
        uint64_t claimed_stages[4]{0u, 0u, 0u, 0u};
        uint32_t claimed_stage_count = 0u;
        {
            std::unique_lock lk(queue_mtx_);
            const bool prefer_compute = (worker_idx == 1u || worker_idx >= 4u);
            const bool allow_mega     = !is_fast_path_worker;
            const uint64_t cur_frame  = current_present_frame_.load(std::memory_order_relaxed);
            auto is_compute_job = [](const CompileJob& j) -> bool { return j.is_compute; };
            auto job_cost = [&](const CompileJob& j) -> size_t {
                return pending_stage_cost(1u, j.vs.hash, j.vs.rdna2_code.size(), completed_stage_hashes_) +
                       pending_stage_cost(4u, j.ms.hash, j.ms.rdna2_code.size(), completed_stage_hashes_) +
                       pending_stage_cost(2u, j.ps.hash, j.ps.rdna2_code.size(), completed_stage_hashes_) +
                       pending_stage_cost(3u, j.cs.hash, j.cs.rdna2_code.size(), completed_stage_hashes_);
            };
            auto job_max_pending_stage = [&](const CompileJob& j) -> size_t {
                size_t m = pending_stage_cost(1u, j.vs.hash, j.vs.rdna2_code.size(), completed_stage_hashes_);
                m = (std::max)(m, pending_stage_cost(4u, j.ms.hash, j.ms.rdna2_code.size(), completed_stage_hashes_));
                m = (std::max)(m, pending_stage_cost(2u, j.ps.hash, j.ps.rdna2_code.size(), completed_stage_hashes_));
                m = (std::max)(m, pending_stage_cost(3u, j.cs.hash, j.cs.rdna2_code.size(), completed_stage_hashes_));
                return m;
            };
            auto job_is_mega = [&](const CompileJob& j) -> bool {
                return job_max_pending_stage(j) >= kMegaStageBytesThreshold;
            };
            auto job_has_inflight_stage = [&](const CompileJob& j) -> bool {
                auto chk = [&](uint32_t kind, const StagePayload& sp) -> bool {
                    if (sp.hash == 0u || sp.rdna2_code.empty()) return false;
                    const uint64_t sk = make_stage_cache_key(kind, sp.hash);
                    if (completed_stage_hashes_.find(sk) != completed_stage_hashes_.end()) return false;
                    return queue_inflight_stages_.find(sk) != queue_inflight_stages_.end();
                };
                return chk(1u, j.vs) || chk(4u, j.ms) || chk(2u, j.ps) || chk(3u, j.cs);
            };
            auto has_zero_cost_job = [&](const std::deque<CompileJob>& q) -> bool {
                for (const auto& j : q) {
                    if (job_cost(j) == 0u) return true;
                }
                return false;
            };
            auto has_work = [&]() -> bool {
                if (is_fast_path_worker) {
                    if (!variant_jobs_.empty()) return true;
                    if (has_zero_cost_job(priority_jobs_)) return true;
                    return has_zero_cost_job(jobs_);
                }
                // R2d: cold workers (#2..#5) never consume variant_jobs_; waking on
                // variant_jobs_ would cause a 4-core busy-spin on queue_mtx_.
                if (!priority_jobs_.empty()) return true;
                return !jobs_.empty();
            };
            if (worker_idx == 0u && !bink_busy &&
                dirty_stores_pending_.load(std::memory_order_relaxed) > 0u) {
                queue_cv_.wait_for(lk, std::chrono::milliseconds(250), [&] {
                    return stop_workers_ || has_work() ||
                           async_flush_requested_.load(std::memory_order_acquire);
                });
            } else {
                queue_cv_.wait(lk, [&] {
                    return stop_workers_ || has_work() ||
                           (worker_idx == 0u && async_flush_requested_.load(std::memory_order_acquire));
                });
            }
            if (stop_workers_) break;

            struct JobRank {
                int      tier  = -1;
                int64_t  score = INT64_MIN;
                size_t   cost  = SIZE_MAX;
                bool     mega  = false;
            };
            auto rank_job = [&](const CompileJob& j) -> JobRank {
                JobRank r{};
                r.cost = job_cost(j);
                r.mega = job_is_mega(j);
                DemandMeta dm{};
                if (auto dit = job_demand_.find(j.pso_key); dit != job_demand_.end()) {
                    dm = dit->second;
                }
                if (dm.pass_priority == 0u && j.has_hint_rt_sig) {
                    dm.pass_priority = rt_sig_pass_priority(j.hint_rt_sig);
                }
                const uint64_t age = (dm.last_used_frame > 0u && cur_frame >= dm.last_used_frame)
                    ? (cur_frame - dm.last_used_frame) : UINT64_MAX;
                const bool is_hot  = (age <= 45u);
                const bool is_warm = (age <= 240u);
                const bool is_3d_key_pass = (!j.is_compute && dm.pass_priority >= 3u);
                if (r.cost == 0u) {
                    r.tier = is_hot ? 5 : 4;
                    r.score = static_cast<int64_t>(dm.pass_priority) * 1000000LL +
                              static_cast<int64_t>((std::min<uint32_t>)(dm.active_hits, 50000u)) * 64LL;
                } else if (is_hot && is_3d_key_pass) {
                    r.tier = 3;
                    r.score = static_cast<int64_t>(dm.pass_priority) * 250000LL +
                              static_cast<int64_t>((std::min<uint32_t>)(dm.active_hits, 20000u)) * 2048LL -
                              static_cast<int64_t>((std::min<size_t>)(r.cost / 16u, 100000u));
                } else if (is_hot) {
                    r.tier = 2;
                    r.score = static_cast<int64_t>(dm.pass_priority) * 250000LL +
                              static_cast<int64_t>((std::min<uint32_t>)(dm.active_hits, 20000u)) * 1024LL -
                              static_cast<int64_t>((std::min<size_t>)(r.cost / 32u, 100000u));
                } else if (is_warm) {
                    r.tier = 1;
                    r.score = static_cast<int64_t>(dm.pass_priority) * 500000LL +
                              static_cast<int64_t>((std::min<uint32_t>)(dm.active_hits, 20000u)) * 32LL -
                              static_cast<int64_t>((std::min<size_t>)(r.cost / 32u, 200000u));
                } else {
                    r.tier = 0;
                    r.score = -static_cast<int64_t>(r.cost);
                }
                return r;
            };
            auto rank_better = [](const JobRank& a, const JobRank& b) -> bool {
                if (a.tier != b.tier) return a.tier > b.tier;
                if (a.score != b.score) return a.score > b.score;
                return a.cost < b.cost;
            };

            auto has_ready_fast_job = [&](const std::deque<CompileJob>& q) -> bool {
                for (const auto& j : q) {
                    if (job_has_inflight_stage(j)) continue;
                    if (!job_is_mega(j)) return true;
                }
                return false;
            };
            const uint32_t mega_limit = has_ready_fast_job(priority_jobs_)
                ? kMaxMegaWhileFastPending
                : kMaxMegaWhenNoFast;

            bool skipped_mega_blocked = false;
            bool skipped_inflight = false;
            auto pick_best = [&](std::deque<CompileJob>& q, bool want_compute, bool allow_mega_pick, bool only_zero_cost) -> CompileJob* {
                CompileJob* best = nullptr;
                JobRank best_rank{};
                for (auto& j : q) {
                    if (is_compute_job(j) != want_compute) continue;
                    const JobRank rk = rank_job(j);
                    if (only_zero_cost && rk.cost != 0u) continue;
                    if (rk.cost > 0u && job_has_inflight_stage(j)) {
                        skipped_inflight = true;
                        continue;
                    }
                    if (rk.mega && (!allow_mega_pick || mega_slots_active_ >= mega_limit)) {
                        skipped_mega_blocked = true;
                        continue;
                    }
                    if (!best || rank_better(rk, best_rank)) {
                        best = &j;
                        best_rank = rk;
                    }
                }
                return best;
            };
            auto erase_job = [](std::deque<CompileJob>& q, CompileJob* ptr) {
                for (auto it = q.begin(); it != q.end(); ++it) {
                    if (&(*it) == ptr) { q.erase(it); return; }
                }
            };

            // 1) Async variant creation: Fast-Path workers (0..1) own variants with top priority.
            if (!variant_jobs_.empty() && is_fast_path_worker) {
                size_t best_vi = 0u;
                uint8_t best_vp = variant_jobs_[0].pass_priority;
                for (size_t vi = 1u; vi < variant_jobs_.size(); ++vi) {
                    if (variant_jobs_[vi].pass_priority > best_vp) {
                        best_vp = variant_jobs_[vi].pass_priority;
                        best_vi = vi;
                    }
                }
                const PendingVariantJob pv = variant_jobs_[best_vi];
                variant_jobs_.erase(variant_jobs_.begin() + static_cast<std::ptrdiff_t>(best_vi));
                vjob.pso_key    = pv.pso_key;
                vjob.rt_sig     = pv.rt_sig;
                vjob.is_compute = pv.is_compute;
                vjob.active     = true;
            }

            // 2) Fast-Path workers (0..1): strictly cost == 0 (never touch cold DXC queue).
            if (is_fast_path_worker && !vjob.active) {
                CompileJob* best = nullptr;
                std::deque<CompileJob>* src_q = nullptr;
                if (!priority_jobs_.empty()) {
                    best = pick_best(priority_jobs_, prefer_compute, false, true);
                    if (!best) best = pick_best(priority_jobs_, !prefer_compute, false, true);
                    if (best) src_q = &priority_jobs_;
                }
                if (!best && !jobs_.empty()) {
                    best = pick_best(jobs_, prefer_compute, false, true);
                    if (!best) best = pick_best(jobs_, !prefer_compute, false, true);
                    if (best) src_q = &jobs_;
                }
                if (best && src_q) {
                    job = std::move(*best);
                    erase_job(*src_q, best);
                    picked_fast_path = true;
                }
            }

            // 3) Cold DXC pool workers (2..5): active-demand order + mega-shader isolation.
            if (!is_fast_path_worker && !vjob.active && !priority_jobs_.empty()) {
                CompileJob* best = nullptr;
                if (!prefer_compute) {
                    best = pick_best(priority_jobs_, false, allow_mega, false);
                    if (!best) best = pick_best(priority_jobs_, true, false, false);
                } else if (worker_idx == 4u) {
                    // Dedicated Compute lane: prioritize active-demand Compute first so CS never starves.
                    best = pick_best(priority_jobs_, true, allow_mega, false);
                    if (!best) best = pick_best(priority_jobs_, false, false, false);
                } else {
                    CompileJob* best_cs  = pick_best(priority_jobs_, true, allow_mega, false);
                    CompileJob* best_gfx = pick_best(priority_jobs_, false, allow_mega, false);
                    if (best_gfx && (!best_cs || rank_job(*best_gfx).tier > rank_job(*best_cs).tier)) {
                        best = best_gfx;
                    } else {
                        best = best_cs;
                    }
                }
                if (best) {
                    const bool mega = job_is_mega(*best);
                    picked_fast_path = (job_cost(*best) == 0u);
                    job = std::move(*best);
                    erase_job(priority_jobs_, best);
                    if (mega) {
                        ++mega_slots_active_;
                        acquired_mega_slot = true;
                    }
                }
            }

            // 4) Eager/queued PSO jobs (cold fallback): only cold pool workers.
            if (!is_fast_path_worker && !vjob.active && job.pso_key == 0u && !jobs_.empty()) {
                CompileJob* best = pick_best(jobs_, prefer_compute, allow_mega, false);
                if (!best) best = pick_best(jobs_, !prefer_compute, allow_mega && worker_idx == 5u, false);
                if (best) {
                    const bool mega = job_is_mega(*best);
                    picked_fast_path = (job_cost(*best) == 0u);
                    job = std::move(*best);
                    erase_job(jobs_, best);
                    if (mega) {
                        ++mega_slots_active_;
                        acquired_mega_slot = true;
                    }
                }
            }

            if (!vjob.active && job.pso_key == 0u) {
                if (skipped_mega_blocked) {
                    mega_jobs_isolated_.fetch_add(1, std::memory_order_relaxed);
                }
                if (skipped_inflight || skipped_mega_blocked) {
                    jobs_deferred_.fetch_add(1, std::memory_order_relaxed);
                }
                // Always sleep until queue_epoch_ advances (or variant arrives for Fast-Path)
                // so neither Fast-Path nor cold workers can ever busy-spin on queue_mtx_.
                const uint64_t wait_epoch = queue_epoch_;
                queue_cv_.wait_for(lk, std::chrono::milliseconds(100), [&] {
                    return stop_workers_ || queue_epoch_ != wait_epoch ||
                           (is_fast_path_worker && !variant_jobs_.empty());
                });
                continue;
            }

            // Claim pending stages in queue_inflight_stages_ so no other worker picks a duplicate.
            if (!vjob.active && job.pso_key != 0u) {
                auto claim = [&](uint32_t kind, const StagePayload& sp) {
                    if (sp.hash == 0u || sp.rdna2_code.empty()) return;
                    const uint64_t sk = make_stage_cache_key(kind, sp.hash);
                    if (completed_stage_hashes_.find(sk) != completed_stage_hashes_.end()) return;
                    ++queue_inflight_stages_[sk];
                    if (claimed_stage_count < 4u) claimed_stages[claimed_stage_count++] = sk;
                };
                claim(1u, job.vs);
                claim(4u, job.ms);
                claim(2u, job.ps);
                claim(3u, job.cs);
            }
        }

        // R13/R2d: materialize a background PSO variant (Graphics, Mesh, or Compute) off the executor thread.
        if (vjob.active) {
            if (vjob.is_compute) {
                std::vector<uint8_t> cs_copy;
                bool body_ready = false;
                {
                    std::lock_guard lk(pso_mtx_);
                    auto it = records_.find(vjob.pso_key);
                    if (it != records_.end() && it->second.is_compute && it->second.dxil_ready &&
                        !it->second.compute_pso) {
                        cs_copy = it->second.cs_dxil;
                        body_ready = !cs_copy.empty();
                    }
                }
                if (body_ready) {
                    ID3D12PipelineState* pso = create_native_compute_pso(
                        cs_copy, make_lib_key_w("CS", vjob.pso_key, 0));
                    if (pso) {
                        std::lock_guard lk(pso_mtx_);
                        auto it = records_.find(vjob.pso_key);
                        if (it != records_.end() && it->second.is_compute) {
                            if (!it->second.compute_pso) {
                                it->second.compute_pso = pso;
                            } else {
                                pso->Release();
                            }
                        } else {
                            pso->Release();
                        }
                    }
                }
                {
                    std::lock_guard lk(pso_mtx_);
                    auto it = records_.find(vjob.pso_key);
                    if (it != records_.end()) it->second.compute_pso_inflight = false;
                }
                continue;
            }
            std::vector<uint8_t> vs_copy, ms_copy, ps_copy;
            uint8_t vs_param_cnt = 0;
            bool has_blend = false;
            D3D12_BLEND_DESC blend_copy{};
            bool has_ds = false;
            D3D12_DEPTH_STENCIL_DESC ds_copy{};
            bool is_mesh = false;
            bool body_ready = false;
            {
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(vjob.pso_key);
                if (it != records_.end() && it->second.dxil_ready) {
                    is_mesh      = it->second.is_mesh;
                    vs_param_cnt = it->second.vs_param_count;
                    vs_copy      = it->second.vs_dxil;
                    ms_copy      = it->second.ms_dxil;
                    ps_copy      = it->second.ps_dxil;
                    has_blend    = it->second.has_blend_desc;
                    if (has_blend) blend_copy = it->second.guest_blend_desc;
                    has_ds       = it->second.has_ds_desc;
                    if (has_ds) ds_copy = it->second.guest_ds_desc;
                    body_ready   = is_mesh ? !ms_copy.empty() : !vs_copy.empty();
                }
            }
            if (body_ready) {
                const uint64_t sig_h = vjob.rt_sig.hash();
                ID3D12PipelineState* pso = nullptr;
                if (is_mesh) {
                    pso = create_native_mesh_pso(
                        ms_copy, ps_copy, vjob.rt_sig,
                        make_lib_key_w("M3", vjob.pso_key, sig_h),
                        has_blend ? &blend_copy : nullptr,
                        has_ds ? &ds_copy : nullptr, vjob.pso_key);
                } else {
                    pso = create_native_graphics_pso(
                        vs_copy, ps_copy, vjob.rt_sig,
                        make_lib_key_w(vjob.rt_sig.is_rectlist ? "G3R2" : "G3", vjob.pso_key, sig_h), vs_param_cnt,
                        has_blend ? &blend_copy : nullptr,
                        has_ds ? &ds_copy : nullptr, vjob.pso_key);
                }
                if (pso) {
                    std::lock_guard lk(pso_mtx_);
                    auto it = records_.find(vjob.pso_key);
                    if (it != records_.end()) {
                        auto [vit, inserted] = it->second.gfx_variants.emplace(sig_h, pso);
                        if (!inserted) pso->Release();
                    } else {
                        pso->Release();
                    }
                }
            }
            // R13: release the in-flight mark so a failed build can be retried later
            // (one attempt per round-trip, never a per-draw retry storm).
            {
                const uint64_t done_sig = vjob.rt_sig.hash();
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(vjob.pso_key);
                if (it != records_.end()) it->second.variant_inflight.erase(done_sig);
            }
            continue;
        }

        bool compiled_cold = false;
        const CompileOutcome outcome = process_job(job, compiled_cold);
        (void)outcome;
        if (picked_fast_path && !compiled_cold) {
            fast_path_jobs_done_.fetch_add(1, std::memory_order_relaxed);
        }

        if (acquired_mega_slot || claimed_stage_count > 0u) {
            {
                std::lock_guard lk(queue_mtx_);
                if (acquired_mega_slot && mega_slots_active_ > 0u) {
                    --mega_slots_active_;
                }
                for (uint32_t ci = 0u; ci < claimed_stage_count; ++ci) {
                    auto it = queue_inflight_stages_.find(claimed_stages[ci]);
                    if (it != queue_inflight_stages_.end()) {
                        if (it->second <= 1u) queue_inflight_stages_.erase(it);
                        else --it->second;
                    }
                }
                ++queue_epoch_;
            }
            queue_cv_.notify_all();
        }

        // Yield briefly after a cold DXC compile during Bink2 4K playback.
        if (compiled_cold && mendoza::bink::is_bink_video_active()) {
            Sleep(3);
        }
    }
}

const std::vector<uint8_t>& Dx12PipelineManager::get_or_create_rectlist_gs_dxil(uint8_t param_count) {
    const uint8_t clamped = (std::min<uint8_t>)(param_count, 16u);
    std::lock_guard lk(rectlist_gs_mtx_);
    if (auto it = rectlist_gs_cache_.find(clamped); it != rectlist_gs_cache_.end()) {
        return it->second;
    }

    std::ostringstream os;
    os << "struct GSIO {\n"
       << "    float4 pos : SV_Position;\n";
    for (uint8_t k = 0; k < clamped; ++k) {
        os << "    float4 p" << static_cast<unsigned>(k)
           << " : TEXCOORD" << static_cast<unsigned>(k) << ";\n";
    }
    os << "};\n"
       << "[maxvertexcount(6)]\n"
       << "void main(triangle GSIO v[3], inout TriangleStream<GSIO> stream) {\n"
       << "    float2 q0 = v[0].pos.xy / (abs(v[0].pos.w) > 1e-6 ? v[0].pos.w : 1.0);\n"
       << "    float2 q1 = v[1].pos.xy / (abs(v[1].pos.w) > 1e-6 ? v[1].pos.w : 1.0);\n"
       << "    float2 q2 = v[2].pos.xy / (abs(v[2].pos.w) > 1e-6 ? v[2].pos.w : 1.0);\n"
       << "    float d12 = dot(q2 - q1, q2 - q1);\n"
       << "    float d02 = dot(q2 - q0, q2 - q0);\n"
       << "    float d01 = dot(q1 - q0, q1 - q0);\n"
       << "    float dmax = max(d12, max(d02, d01));\n"
       << "    if (dmax <= 1e-12) {\n"
       << "        stream.Append(v[0]); stream.Append(v[1]); stream.Append(v[2]);\n"
       << "        stream.RestartStrip();\n"
       << "        return;\n"
       << "    }\n"
       << "    GSIO v_right, v_a, v_b;\n"
       << "    if (d12 >= d02 && d12 >= d01) {\n"
       << "        v_right = v[0]; v_a = v[1]; v_b = v[2];\n"
       << "    } else if (d02 >= d01) {\n"
       << "        v_right = v[1]; v_a = v[2]; v_b = v[0];\n"
       << "    } else {\n"
       << "        v_right = v[2]; v_a = v[0]; v_b = v[1];\n"
       << "    }\n"
       << "    GSIO v3;\n"
       << "    v3.pos = v_a.pos + v_b.pos - v_right.pos;\n";
    for (uint8_t k = 0; k < clamped; ++k) {
        os << "    v3.p" << static_cast<unsigned>(k)
           << " = v_a.p" << static_cast<unsigned>(k)
           << " + v_b.p" << static_cast<unsigned>(k)
           << " - v_right.p" << static_cast<unsigned>(k) << ";\n";
    }
    os << "    stream.Append(v_right); stream.Append(v_a); stream.Append(v_b);\n"
       << "    stream.RestartStrip();\n"
       << "    stream.Append(v_a); stream.Append(v3); stream.Append(v_b);\n"
       << "    stream.RestartStrip();\n"
       << "}\n";

    mendoza::shader::DxilCompileRequest req{};
    req.source_name    = "rectlist_expand_p" + std::to_string(clamped) + ".hlsl";
    req.hlsl_source    = os.str();
    req.target_profile = "gs_6_6";
    req.entry_point    = "main";
    req.shader_hash    = 0x524543544C535500ULL | static_cast<uint64_t>(clamped);
    req.bypass_cache   = false;

    mendoza::shader::DxilCompileResult res{};
    if (mendoza::shader::DxilCompiler::instance().compile(req, res) && res.ok && !res.dxil.empty()) {
        spdlog::info("[Dx12Pipeline] Compiled RECTLIST gs_6_6 (params={}, dxil={}B, signed={}, cache_hit={})",
                     static_cast<unsigned>(clamped), res.dxil.size(),
                     res.is_signed ? 1 : 0, res.from_cache ? 1 : 0);
        auto [it, _] = rectlist_gs_cache_.emplace(clamped, std::move(res.dxil));
        return it->second;
    }
    spdlog::warn("[Dx12Pipeline] Failed to compile RECTLIST gs_6_6 (params={}): {}",
                 static_cast<unsigned>(clamped), res.error_msg);
    auto [it, _] = rectlist_gs_cache_.emplace(clamped, std::vector<uint8_t>{});
    return it->second;
}

Dx12PipelineManager::CompileOutcome Dx12PipelineManager::process_job(const CompileJob& job, bool& out_compiled_cold) {
    out_compiled_cold = false;
    auto& translator = mendoza::shader::DxilTranslator::instance();
    std::vector<uint8_t> vs_dxil;
    std::vector<uint8_t> ms_dxil;
    std::vector<uint8_t> ps_dxil;
    std::vector<uint8_t> cs_dxil;
    bool ok = true;
    const uint8_t vs_param_cnt = (!job.is_compute && !job.is_mesh)
        ? compute_vs_param_count(job.vs.rdna2_code) : 0u;

    auto translate_one = [&](const StagePayload& sp, ShaderStage st,
                             std::vector<uint8_t>& out_dxil) -> bool {
        if (sp.rdna2_code.empty()) return true;
        // R13/R2d: deduplicate in-flight lifting by (stage_kind, hash).
        const uint64_t sk = (sp.hash != 0u) ? make_stage_cache_key(sp.stage_kind, sp.hash) : 0u;
        bool owns_stage = false;
        if (sk != 0u) {
            std::unique_lock lk(stage_mtx_);
            for (;;) {
                if (in_flight_stage_hashes_.find(sk) == in_flight_stage_hashes_.end()) {
                    in_flight_stage_hashes_.emplace(sk, 1u);
                    owns_stage = true;
                    break;
                }
                if (!stage_cv_.wait_for(lk, std::chrono::seconds(90), [&] {
                        return in_flight_stage_hashes_.find(sk) == in_flight_stage_hashes_.end();
                    })) {
                    owns_stage = true; // owner is stuck/very slow: compile it ourselves
                    break;
                }
            }
        }
        auto release_stage = [&]() {
            if (!owns_stage || sk == 0u) return;
            {
                std::lock_guard lk(stage_mtx_);
                in_flight_stage_hashes_.erase(sk);
            }
            stage_cv_.notify_all();
        };

        XboxShaderStageInfo info{};
        info.stage = st;
        info.code_ptr = sp.rdna2_code.data();
        info.code_size = sp.rdna2_code.size();
        info.prologue_bytes = detect_xbox_shader_prologue(sp.rdna2_code.data(), sp.rdna2_code.size());
        const auto dxc_t0 = std::chrono::steady_clock::now();
        mendoza::shader::TranslatedShader tr{};
        if (!translator.translate_stage_detailed(info, tr, false, false) || tr.dxil.empty()) {
            release_stage();
            return false;
        }
        if (!tr.from_cache) {
            const auto dxc_us = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - dxc_t0).count());
            record_dxc_sample(static_cast<uint32_t>((std::min<uint64_t>)(dxc_us, UINT32_MAX)));
            out_compiled_cold = true;
        }
        if (sk != 0u) {
            bool newly_cached = false;
            {
                std::lock_guard lk(queue_mtx_);
                newly_cached = completed_stage_hashes_.insert(sk).second;
                if (newly_cached) ++queue_epoch_;
            }
            if (newly_cached) queue_cv_.notify_all();
        }
        out_dxil = std::move(tr.dxil);
        release_stage();
        return true;
    };

    if (job.is_compute) {
        ok = translate_one(job.cs, ShaderStage::Compute, cs_dxil) && !cs_dxil.empty();
    } else if (job.is_mesh) {
        const bool ms_ok = translate_one(job.ms, ShaderStage::Mesh, ms_dxil);
        const bool ps_ok = translate_one(job.ps, ShaderStage::Pixel, ps_dxil);
        if (ms_dxil.empty()) ms_dxil = fallback_ms_dxil_;
        if (ps_dxil.empty()) ps_dxil = fallback_ps_dxil_;
        ok = (ms_ok || ps_ok) && !ms_dxil.empty();
    } else {
        const bool vs_ok = translate_one(job.vs, ShaderStage::Vertex, vs_dxil);
        const bool ps_ok = translate_one(job.ps, ShaderStage::Pixel, ps_dxil);
        if (vs_dxil.empty()) vs_dxil = fallback_vs_dxil_;
        if (ps_dxil.empty()) ps_dxil = fallback_ps_dxil_;
        ok = (vs_ok || ps_ok) && !vs_dxil.empty() && !ps_dxil.empty();
    }

    // Pre-materialize native Compute PSO (and Graphics/Mesh PSO when RT signature hint is known)
    // on the background worker so ID3D12PipelineLibrary1 populates and gets high lib_hit rates.
    // R2d: Never fabricate a synthetic RGBA8_UNORM RT signature for Mesh PSOs without a real
    // hint_rt_sig — unused Mesh variants take up to 14s in the driver and contend with Bink2 4K.
    ID3D12PipelineState* prebuilt_cs  = nullptr;
    ID3D12PipelineState* prebuilt_gfx = nullptr;
    uint64_t prebuilt_sig_h = 0;
    const bool debug_layer_on = Dx12ContextManager::instance().ctx().debug_layer_enabled;
    if (ok && !debug_layer_on && !mendoza::bink::is_bink_video_active()) {
        // R2d: Never run speculative PSO prebuild (not even Load*Pipeline) under D3D12 Debug Layer
        // or for giant >=256 KB DXIL shaders — D3D12SDKLayers validates full DXIL inside
        // LoadComputePipeline while holding lib_mtx_ for >20s. On-demand variant/compute jobs
        // still materialize every PSO actually used by the frame.
        constexpr size_t kMaxSpeculativePrebuildDxilBytes = 262144u;
        if (job.is_compute) {
            if (cs_dxil.size() < kMaxSpeculativePrebuildDxilBytes) {
                prebuilt_cs = create_native_compute_pso(
                    cs_dxil, make_lib_key_w("CS", job.pso_key, 0), true, nullptr);
            }
        } else if (job.is_mesh) {
            if (job.has_hint_rt_sig &&
                (job.hint_rt_sig.num_rtvs > 0 ||
                 job.hint_rt_sig.dsv_format != DXGI_FORMAT_UNKNOWN) &&
                (ms_dxil.size() + ps_dxil.size() < kMaxSpeculativePrebuildDxilBytes)) {
                prebuilt_sig_h = job.hint_rt_sig.hash();
                prebuilt_gfx = create_native_mesh_pso(
                    ms_dxil, ps_dxil, job.hint_rt_sig,
                    make_lib_key_w("M3", job.pso_key, prebuilt_sig_h),
                    job.has_blend_desc ? &job.guest_blend_desc : nullptr,
                    job.has_ds_desc ? &job.guest_ds_desc : nullptr,
                    job.pso_key, true, nullptr);
            }
        } else if (job.has_hint_rt_sig &&
                   (job.hint_rt_sig.num_rtvs > 0 ||
                    job.hint_rt_sig.dsv_format != DXGI_FORMAT_UNKNOWN) &&
                   (vs_dxil.size() + ps_dxil.size() < kMaxSpeculativePrebuildDxilBytes)) {
            prebuilt_sig_h = job.hint_rt_sig.hash();
            prebuilt_gfx = create_native_graphics_pso(
                vs_dxil, ps_dxil, job.hint_rt_sig,
                make_lib_key_w(job.hint_rt_sig.is_rectlist ? "G3R2" : "G3", job.pso_key, prebuilt_sig_h),
                vs_param_cnt,
                job.has_blend_desc ? &job.guest_blend_desc : nullptr,
                job.has_ds_desc ? &job.guest_ds_desc : nullptr,
                job.pso_key, true, nullptr);
        }
    }

    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(job.pso_key);
        if (it != records_.end() && it->second.is_compute == job.is_compute) {
            if (ok) {
                it->second.vs_dxil        = std::move(vs_dxil);
                it->second.ms_dxil        = std::move(ms_dxil);
                it->second.ps_dxil        = std::move(ps_dxil);
                it->second.cs_dxil        = std::move(cs_dxil);
                it->second.vs_param_count = vs_param_cnt;
                it->second.dxil_ready     = true;
                if (prebuilt_cs) {
                    if (!it->second.compute_pso) {
                        it->second.compute_pso = prebuilt_cs;
                        prebuilt_cs = nullptr;
                    }
                }
                if (prebuilt_gfx) {
                    auto [vit, inserted] = it->second.gfx_variants.emplace(prebuilt_sig_h, prebuilt_gfx);
                    if (inserted) {
                        prebuilt_gfx = nullptr;
                    }
                }
                if (job.is_compute) {
                    pso_cs_ready_.fetch_add(1, std::memory_order_relaxed);
                } else if (job.is_mesh) {
                    pso_mesh_ready_.fetch_add(1, std::memory_order_relaxed);
                } else {
                    pso_gfx_ready_.fetch_add(1, std::memory_order_relaxed);
                }
            } else {
                it->second.dxil_failed = true;
                pso_failed_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    if (prebuilt_cs)  prebuilt_cs->Release();
    if (prebuilt_gfx) prebuilt_gfx->Release();
    pso_compiling_.fetch_sub(1, std::memory_order_relaxed);
    {
        std::lock_guard lk(queue_mtx_);
        job_demand_.erase(job.pso_key);
    }
    return CompileOutcome::Done;
}

uint8_t Dx12PipelineManager::rt_sig_pass_priority(const GraphicsRtSignature& sig) {
    if (sig.num_rtvs >= 2u) return 4u; // G-Buffer MRT
    for (uint8_t i = 0; i < sig.num_rtvs && i < 8u; ++i) {
        const DXGI_FORMAT f = sig.rtv_formats[i];
        if (f == DXGI_FORMAT_R16G16B16A16_FLOAT ||
            f == DXGI_FORMAT_R11G11B10_FLOAT ||
            f == DXGI_FORMAT_R10G10B10A2_UNORM) {
            return 4u; // SceneColor HDR / Post0 / Post1
        }
    }
    if (sig.dsv_format != DXGI_FORMAT_UNKNOWN || sig.is_rectlist != 0u) return 3u;
    if (sig.num_rtvs >= 1u) return 2u;
    return 1u;
}

void Dx12PipelineManager::record_dxc_sample(uint32_t us) {
    std::lock_guard lk(latency_mtx_);
    dxc_samples_us_[dxc_sample_cursor_ % dxc_samples_us_.size()] = us;
    ++dxc_sample_cursor_;
    if (dxc_sample_count_ < dxc_samples_us_.size()) ++dxc_sample_count_;
    if (us > dxc_max_us_) dxc_max_us_ = us;
}

void Dx12PipelineManager::record_pso_create_sample(uint32_t us) {
    uint32_t cur = pso_create_max_us_.load(std::memory_order_relaxed);
    while (us > cur && !pso_create_max_us_.compare_exchange_weak(cur, us, std::memory_order_relaxed)) {}
}

void Dx12PipelineManager::seed_completed_stages_from_disk() {
    char abi_suffix[24]{};
    std::snprintf(abi_suffix, sizeof(abi_suffix), "_%08x.dxil", mendoza::shader::current_lifter_abi_hash());
    const std::string suffix(abi_suffix);

    std::vector<std::filesystem::path> dirs;
    if (const char* lap = std::getenv("LOCALAPPDATA"); lap && *lap) {
        dirs.push_back(std::filesystem::path(lap) / "Mendoza" / "GTA_VI" / "shader_cache");
    }
    if (!cache_dir_.empty()) {
        dirs.push_back(cache_dir_ / "dxil");
    }

    uint64_t seeded = 0u;
    {
        std::lock_guard lk(queue_mtx_);
        for (const auto& dir : dirs) {
            std::error_code ec;
            if (!std::filesystem::exists(dir, ec) || !std::filesystem::is_directory(dir, ec)) continue;
            for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
                if (ec) break;
                if (!ent.is_regular_file(ec)) continue;
                const std::string fname = ent.path().filename().string();
                if (fname.size() < suffix.size() + 17u) continue;
                if (fname.compare(fname.size() - suffix.size(), suffix.size(), suffix) != 0) continue;
                const size_t hash_pos = fname.size() - suffix.size() - 16u;
                if (hash_pos == 0u || fname[hash_pos - 1u] != '_') continue;
                const uint32_t st_kind = parse_stage_kind_from_prefix(fname, hash_pos - 1u);
                if (st_kind == 0u) continue;
                uint64_t sh = 0u;
                if (parse_hex_u64_exact(fname, hash_pos, 16u, sh) && sh != 0u) {
                    if (completed_stage_hashes_.insert(make_stage_cache_key(st_kind, sh)).second) {
                        ++seeded;
                    }
                }
            }
        }
    }
    cache_seeded_stages_.store(seeded, std::memory_order_relaxed);
    spdlog::info("[Dx12Pipeline] Seeded {} cached DXIL stages from disk (abi=0x{:08X})",
                 seeded, mendoza::shader::current_lifter_abi_hash());
}

void Dx12PipelineManager::note_pso_demand(uint64_t pso_key, uint8_t pass_priority) {
    if (pso_key == 0u) return;
    const uint64_t cur_frame = current_present_frame_.load(std::memory_order_relaxed);
    bool should_sync = false;
    bool need_promote = false;
    DemandMeta dm{};
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || it->second.dxil_ready || it->second.dxil_failed) return;
        auto& rec = it->second;
        ++rec.active_hits;
        rec.last_used_frame = cur_frame;
        const bool prio_up = (pass_priority > rec.pass_priority);
        if (prio_up) rec.pass_priority = pass_priority;
        if (!rec.priority_boosted) {
            rec.priority_boosted = true;
            need_promote = true;
            should_sync = true;
        } else if (prio_up ||
                   (cur_frame >= rec.last_synced_frame && (cur_frame - rec.last_synced_frame) >= 16u) ||
                   (rec.active_hits - rec.last_synced_hits) >= 64u) {
            should_sync = true;
        }
        if (should_sync) {
            rec.last_synced_frame = cur_frame;
            rec.last_synced_hits  = rec.active_hits;
            dm.active_hits        = rec.active_hits;
            dm.last_used_frame    = rec.last_used_frame;
            dm.pass_priority      = rec.pass_priority;
        }
    }
    if (!should_sync) return;
    bool promoted = false;
    {
        std::lock_guard lk(queue_mtx_);
        job_demand_[pso_key] = dm;
        if (need_promote) {
            auto it = std::find_if(jobs_.begin(), jobs_.end(),
                                   [pso_key](const CompileJob& j) { return j.pso_key == pso_key; });
            if (it != jobs_.end()) {
                priority_jobs_.push_back(std::move(*it));
                jobs_.erase(it);
                promoted = true;
            }
        }
    }
    if (promoted) {
        active_demand_boosts_.fetch_add(1, std::memory_order_relaxed);
        queue_cv_.notify_all();
    }
}

void Dx12PipelineManager::boost_pso_priority(uint64_t pso_key) {
    if (pso_key == 0u) return;
    // R13: the present thread hits this on every fallback draw (~920k in 300 s). Only the
    // first promotion per record ever touches queue_mtx_; later calls are a free check.
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || it->second.dxil_ready || it->second.dxil_failed) return;
        if (it->second.priority_boosted) return;
        it->second.priority_boosted = true;
    }
    bool promoted = false;
    {
        std::lock_guard lk(queue_mtx_);
        auto it = std::find_if(jobs_.begin(), jobs_.end(),
                               [pso_key](const CompileJob& j) { return j.pso_key == pso_key; });
        if (it != jobs_.end()) {
            priority_jobs_.push_back(std::move(*it));
            jobs_.erase(it);
            promoted = true;
        }
    }
    if (promoted) {
        queue_cv_.notify_all();
    }
}

void Dx12PipelineManager::enqueue_variant_on_demand(uint64_t pso_key,
                                                    const GraphicsRtSignature& rt_sig) {
    if (pso_key == 0u || !initialized_.load(std::memory_order_acquire)) return;
    const uint64_t sig_h = rt_sig.hash();
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || !it->second.dxil_ready) return;
        if (it->second.gfx_variants.find(sig_h) != it->second.gfx_variants.end()) return;
        if (it->second.variant_inflight.find(sig_h) != it->second.variant_inflight.end()) return;
        it->second.variant_inflight.emplace(sig_h, 1u);
    }
    bool had_dropped = false;
    PendingVariantJob dropped{};
    {
        std::lock_guard lk(queue_mtx_);
        if (variant_jobs_.size() >= 256u) {
            dropped = variant_jobs_.back();
            had_dropped = true;
            variant_jobs_.pop_back();
        }
        PendingVariantJob pv{};
        pv.pso_key       = pso_key;
        pv.rt_sig        = rt_sig;
        pv.pass_priority = rt_sig_pass_priority(rt_sig);
        pv.is_compute    = false;
        if (pv.pass_priority >= 4u) {
            variant_jobs_.push_front(pv);
        } else {
            variant_jobs_.push_back(pv);
        }
    }
    if (had_dropped) {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(dropped.pso_key);
        if (it != records_.end()) {
            if (dropped.is_compute) {
                it->second.compute_pso_inflight = false;
            } else {
                it->second.variant_inflight.erase(dropped.rt_sig.hash());
            }
        }
    }
    queue_cv_.notify_all();
}

void Dx12PipelineManager::enqueue_compute_pso_on_demand(uint64_t pso_key) {
    if (pso_key == 0u || !initialized_.load(std::memory_order_acquire)) return;
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || !it->second.is_compute || !it->second.dxil_ready) return;
        if (it->second.compute_pso || it->second.compute_pso_inflight) return;
        it->second.compute_pso_inflight = true;
    }
    bool had_dropped = false;
    PendingVariantJob dropped{};
    {
        std::lock_guard lk(queue_mtx_);
        if (variant_jobs_.size() >= 256u) {
            dropped = variant_jobs_.back();
            had_dropped = true;
            variant_jobs_.pop_back();
        }
        PendingVariantJob pv{};
        pv.pso_key       = pso_key;
        pv.pass_priority = 5u;
        pv.is_compute    = true;
        variant_jobs_.push_front(pv);
    }
    if (had_dropped) {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(dropped.pso_key);
        if (it != records_.end()) {
            if (dropped.is_compute) {
                it->second.compute_pso_inflight = false;
            } else {
                it->second.variant_inflight.erase(dropped.rt_sig.hash());
            }
        }
    }
    queue_cv_.notify_all();
}

void Dx12PipelineManager::enqueue_record_on_demand(uint64_t pso_key,
                                                   const GraphicsRtSignature* hint_rt_sig) {
    if (pso_key == 0u || !initialized_.load(std::memory_order_acquire)) return;

    CompileJob job{};
    bool ready_to_push = false;
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || it->second.dxil_ready || it->second.dxil_failed || it->second.enqueued) {
            return;
        }
        auto load_raw = [&](uint64_t h, uint8_t kind, StagePayload& dst) {
            dst.hash = h;
            dst.stage_kind = kind;
            if (h != 0u) {
                auto rit = raw_stage_code_.find(h);
                if (rit != raw_stage_code_.end()) {
                    dst.rdna2_code = rit->second;
                }
            }
        };
        job.pso_key    = pso_key;
        job.is_compute = it->second.is_compute;
        job.is_mesh    = it->second.is_mesh;
        if (hint_rt_sig && (hint_rt_sig->num_rtvs > 0 ||
                            hint_rt_sig->dsv_format != DXGI_FORMAT_UNKNOWN ||
                            hint_rt_sig->is_rectlist != 0)) {
            job.has_hint_rt_sig = true;
            job.hint_rt_sig     = *hint_rt_sig;
        } else if (it->second.has_hint_rt_sig) {
            job.has_hint_rt_sig = true;
            job.hint_rt_sig     = it->second.hint_rt_sig;
        }
        if (it->second.has_blend_desc) {
            job.has_blend_desc   = true;
            job.guest_blend_desc = it->second.guest_blend_desc;
        }
        if (it->second.has_ds_desc) {
            job.has_ds_desc   = true;
            job.guest_ds_desc = it->second.guest_ds_desc;
        }
        load_raw(it->second.vs_hash, 1, job.vs);
        load_raw(it->second.ps_hash, 2, job.ps);
        load_raw(it->second.cs_hash, 3, job.cs);
        load_raw(it->second.ms_hash, 4, job.ms);
        const uint64_t cur_frame = current_present_frame_.load(std::memory_order_relaxed);
        const uint8_t pass_prio = job.has_hint_rt_sig
            ? rt_sig_pass_priority(job.hint_rt_sig)
            : (job.is_compute ? 4u : 2u);
        ++it->second.active_hits;
        it->second.last_used_frame   = cur_frame;
        it->second.pass_priority     = (std::max)(it->second.pass_priority, pass_prio);
        it->second.last_synced_hits  = it->second.active_hits;
        it->second.last_synced_frame = cur_frame;
        it->second.priority_boosted  = true;
        it->second.enqueued = true;
        ready_to_push = true;
    }

    if (ready_to_push) {
        DemandMeta dm{};
        dm.active_hits     = 1u;
        dm.last_used_frame = current_present_frame_.load(std::memory_order_relaxed);
        dm.pass_priority   = job.has_hint_rt_sig
            ? rt_sig_pass_priority(job.hint_rt_sig)
            : (job.is_compute ? 4u : 2u);
        {
            std::lock_guard lk(queue_mtx_);
            job_demand_[job.pso_key] = dm;
            priority_jobs_.push_front(std::move(job));
            ++queue_epoch_;
            pso_compiling_.fetch_add(1, std::memory_order_relaxed);
        }
        active_demand_boosts_.fetch_add(1, std::memory_order_relaxed);
        queue_cv_.notify_all();
    }
}

bool Dx12PipelineManager::can_cold_compile_this_frame() const {
    const uint64_t cur_frame = current_present_frame_.load(std::memory_order_acquire);
    std::lock_guard lk(cold_budget_mtx_);
    if (cur_frame != cold_budget_frame_) {
        cold_budget_frame_ = cur_frame;
        cold_compiles_in_frame_ = 0;
        cold_compile_us_in_frame_ = 0;
    }
    return cold_compiles_in_frame_ < kMaxColdPsoCompilesPerFrame &&
           cold_compile_us_in_frame_ < kMaxColdPsoCompileUsPerFrame;
}

void Dx12PipelineManager::note_cold_compile_this_frame(uint64_t elapsed_us) {
    const uint64_t cur_frame = current_present_frame_.load(std::memory_order_acquire);
    std::lock_guard lk(cold_budget_mtx_);
    if (cur_frame != cold_budget_frame_) {
        cold_budget_frame_ = cur_frame;
        cold_compiles_in_frame_ = 0;
        cold_compile_us_in_frame_ = 0;
    }
    ++cold_compiles_in_frame_;
    cold_compile_us_in_frame_ += elapsed_us;
}

ID3D12PipelineState* Dx12PipelineManager::resolve_graphics_pso(uint64_t pso_key,
                                                               const GraphicsRtSignature& rt_sig,
                                                               bool* out_is_fallback) {
    if (!initialized_.load(std::memory_order_acquire)) return nullptr;

    const uint64_t sig_h = rt_sig.hash();
    std::vector<uint8_t> vs_copy;
    std::vector<uint8_t> ps_copy;
    uint8_t vs_param_cnt = 0;
    bool has_blend = false;
    D3D12_BLEND_DESC blend_copy{};
    bool has_ds = false;
    D3D12_DEPTH_STENCIL_DESC ds_copy{};
    bool ready = false;
    bool need_boost = false;
    bool need_on_demand = false;

    if (pso_key != 0) {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it != records_.end() && !it->second.is_compute && !it->second.is_mesh) {
            if (it->second.dxil_ready) {
                auto vit = it->second.gfx_variants.find(sig_h);
                if (vit != it->second.gfx_variants.end()) {
                    if (out_is_fallback) *out_is_fallback = false;
                    return vit->second;
                }
                // R13: a worker already owns this signature; do not repeat the library
                // lookup (or a synchronous compile) for every fallback draw this frame.
                if (it->second.variant_inflight.find(sig_h) == it->second.variant_inflight.end()) {
                    vs_copy = it->second.vs_dxil;
                    ps_copy = it->second.ps_dxil;
                    vs_param_cnt = it->second.vs_param_count;
                    has_blend = it->second.has_blend_desc;
                    if (has_blend) blend_copy = it->second.guest_blend_desc;
                    has_ds = it->second.has_ds_desc;
                    if (has_ds) ds_copy = it->second.guest_ds_desc;
                    ready = !vs_copy.empty();
                }
            } else if (!it->second.dxil_failed) {
                if (it->second.enqueued) {
                    need_boost = true;
                } else {
                    need_on_demand = true;
                }
            }
        }
    }
    if (need_on_demand) {
        enqueue_record_on_demand(pso_key, &rt_sig);
    } else if (need_boost) {
        note_pso_demand(pso_key, rt_sig_pass_priority(rt_sig));
    }

    if (ready) {
        // R2d: never run cold CreateGraphicsPipelineState synchronously on the executor
        // thread (single cold Mesh/Gfx PSO can stall 1-6s). Hit ID3D12PipelineLibrary1
        // synchronously; on miss, hand off to Fast-Path workers (#0..#1) via variant_jobs_.
        ID3D12PipelineState* pso = create_native_graphics_pso(
            vs_copy, ps_copy, rt_sig,
            make_lib_key_w(rt_sig.is_rectlist ? "G3R2" : "G3", pso_key, sig_h), vs_param_cnt,
            has_blend ? &blend_copy : nullptr,
            has_ds ? &ds_copy : nullptr,
            pso_key,
            /*allow_cold_compile=*/false,
            nullptr);
        if (pso) {
            std::lock_guard lk(pso_mtx_);
            auto it = records_.find(pso_key);
            if (it != records_.end()) {
                auto [vit, inserted] = it->second.gfx_variants.emplace(sig_h, pso);
                if (!inserted) {
                    pso->Release();
                    pso = vit->second;
                }
                if (out_is_fallback) *out_is_fallback = false;
                return pso;
            }
            pso->Release();
        }
        // R13: library miss / no cold budget left -> one background build, then fallback.
        enqueue_variant_on_demand(pso_key, rt_sig);
    }

    fallback_uses_.fetch_add(1, std::memory_order_relaxed);
    if (out_is_fallback) *out_is_fallback = true;
    return get_or_create_fallback_graphics_pso(rt_sig);
}

ID3D12PipelineState* Dx12PipelineManager::resolve_mesh_pso(uint64_t pso_key,
                                                           const GraphicsRtSignature& rt_sig,
                                                           bool* out_is_fallback) {
    if (!initialized_.load(std::memory_order_acquire)) return nullptr;

    const uint64_t sig_h = rt_sig.hash();
    std::vector<uint8_t> ms_copy;
    std::vector<uint8_t> ps_copy;
    bool has_blend = false;
    D3D12_BLEND_DESC blend_copy{};
    bool has_ds = false;
    D3D12_DEPTH_STENCIL_DESC ds_copy{};
    bool ready = false;
    bool need_boost = false;
    bool need_on_demand = false;

    if (pso_key != 0) {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it != records_.end() && !it->second.is_mesh && it->second.is_compute) {
            // Defensive: guest invoked DispatchMesh on a PSO registered as compute-only.
            // Do not spin silently on fallback: report the real stage profile once.
            static std::atomic<uint32_t> s_dispatch_mesh_on_cs_logs{0};
            if (s_dispatch_mesh_on_cs_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
                spdlog::warn("[Dx12Pipeline] DispatchMesh on compute PSO pso=0x{:016X} "
                             "cs_hash=0x{:016X} ms_hash=0x{:016X} (no Mesh stage registered)",
                             pso_key, it->second.cs_hash, it->second.ms_hash);
            }
        }
        if (it != records_.end() && it->second.is_mesh) {
            if (it->second.dxil_ready) {
                auto vit = it->second.gfx_variants.find(sig_h);
                if (vit != it->second.gfx_variants.end()) {
                    if (out_is_fallback) *out_is_fallback = false;
                    return vit->second;
                }
                // R13: worker already owns this signature -> fallback without re-probing.
                if (it->second.variant_inflight.find(sig_h) == it->second.variant_inflight.end()) {
                    ms_copy = it->second.ms_dxil;
                    ps_copy = it->second.ps_dxil;
                    has_blend = it->second.has_blend_desc;
                    if (has_blend) blend_copy = it->second.guest_blend_desc;
                    has_ds = it->second.has_ds_desc;
                    if (has_ds) ds_copy = it->second.guest_ds_desc;
                    ready = !ms_copy.empty();
                }
            } else if (!it->second.dxil_failed) {
                if (it->second.enqueued) {
                    need_boost = true;
                } else {
                    need_on_demand = true;
                }
            }
        }
    }
    if (need_on_demand) {
        enqueue_record_on_demand(pso_key, &rt_sig);
    } else if (need_boost) {
        note_pso_demand(pso_key, rt_sig_pass_priority(rt_sig));
    }

    if (ready) {
        // R2d: never run cold CreatePipelineState(Mesh) synchronously on the executor
        // thread (driver compiles of heavy Mesh/Pixel PSOs stall 1-11s). Library-only
        // probe here; on miss, offload to Fast-Path workers (#0..#1).
        ID3D12PipelineState* pso = create_native_mesh_pso(
            ms_copy, ps_copy, rt_sig, make_lib_key_w("M3", pso_key, sig_h),
            has_blend ? &blend_copy : nullptr,
            has_ds ? &ds_copy : nullptr,
            pso_key,
            /*allow_cold_compile=*/false,
            nullptr);
        if (pso) {
            std::lock_guard lk(pso_mtx_);
            auto it = records_.find(pso_key);
            if (it != records_.end()) {
                auto [vit, inserted] = it->second.gfx_variants.emplace(sig_h, pso);
                if (!inserted) {
                    pso->Release();
                    pso = vit->second;
                }
                if (out_is_fallback) *out_is_fallback = false;
                return pso;
            }
            pso->Release();
        }
        // R13: library miss / no cold budget left -> one background build, then fallback.
        enqueue_variant_on_demand(pso_key, rt_sig);
    }

    fallback_uses_.fetch_add(1, std::memory_order_relaxed);
    if (out_is_fallback) *out_is_fallback = true;
    return get_or_create_fallback_mesh_pso(rt_sig);
}

ID3D12PipelineState* Dx12PipelineManager::resolve_compute_pso(uint64_t pso_key,
                                                              bool* out_is_fallback) {
    if (!initialized_.load(std::memory_order_acquire)) return nullptr;

    std::vector<uint8_t> cs_copy;
    bool ready = false;
    bool need_boost = false;
    bool need_on_demand = false;

    if (pso_key != 0) {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it != records_.end()) {
            // R2d Bloque 2 — General rule (zero hardcoded hashes):
            // When a PSO dispatched via DISPATCH was registered as a single-stage VS-only
            // pipeline (vs_hash != 0, ms_hash == 0, ps_hash == 0, cs_hash == 0, is_compute == false),
            // promote it in-place to Compute so its RDNA2 code is re-hashed and lifted as cs_6_6.
            if (!it->second.is_compute &&
                it->second.cs_hash == 0u &&
                it->second.ms_hash == 0u &&
                it->second.ps_hash == 0u &&
                it->second.vs_hash != 0u) {
                auto raw_it = raw_stage_code_.find(it->second.vs_hash);
                if (raw_it != raw_stage_code_.end() && !raw_it->second.empty()) {
                    const auto& raw = raw_it->second;
                    XboxShaderStageInfo si{};
                    si.stage          = ShaderStage::Compute;
                    si.code_ptr       = raw.data();
                    si.code_size      = raw.size();
                    si.prologue_bytes = detect_xbox_shader_prologue(raw.data(), raw.size());
                    const uint64_t new_cs_hash = compute_rdna2_shader_hash(si);
                    if (new_cs_hash != 0u) {
                        const uint64_t old_vs_hash = it->second.vs_hash;
                        raw_stage_code_.try_emplace(new_cs_hash, raw);
                        it->second.is_compute       = true;
                        it->second.cs_hash          = new_cs_hash;
                        it->second.cs_bytes         = static_cast<uint32_t>(raw.size());
                        it->second.dxil_ready       = false;
                        it->second.dxil_failed      = false;
                        it->second.enqueued         = false;
                        it->second.priority_boosted = false;
                        it->second.compute_pso_inflight = false;
                        it->second.cs_dxil.clear();
                        const uint64_t n_prom = promoted_compute_psos_.fetch_add(1, std::memory_order_relaxed) + 1u;
                        if (n_prom <= 32u) {
                            spdlog::info("[Dx12Pipeline] Promoted single-stage VS PSO 0x{:016X} -> Compute (vs=0x{:016X} -> cs=0x{:016X}, {}B)",
                                         pso_key, old_vs_hash, new_cs_hash, raw.size());
                        }
                    }
                }
            }
            if (it->second.is_compute) {
                if (it->second.dxil_ready) {
                    if (it->second.compute_pso) {
                        if (out_is_fallback) *out_is_fallback = false;
                        return it->second.compute_pso;
                    }
                    if (!it->second.compute_pso_inflight) {
                        cs_copy = it->second.cs_dxil;
                        ready = !cs_copy.empty();
                    }
                } else if (!it->second.dxil_failed) {
                    if (it->second.enqueued) {
                        need_boost = true;
                    } else {
                        need_on_demand = true;
                    }
                }
            }
        }
    }
    if (need_on_demand) {
        enqueue_record_on_demand(pso_key, nullptr);
    } else if (need_boost) {
        note_pso_demand(pso_key, 1u);
    }

    if (ready) {
        // R2d: library-only probe on the executor thread; on miss, offload Compute PSO
        // creation to Fast-Path workers (#0..#1) so DISPATCH never stalls the frame.
        ID3D12PipelineState* pso = create_native_compute_pso(
            cs_copy, make_lib_key_w("CS", pso_key, 0), /*allow_cold_compile=*/false, nullptr);
        if (pso) {
            std::lock_guard lk(pso_mtx_);
            auto it = records_.find(pso_key);
            if (it != records_.end()) {
                if (!it->second.compute_pso) {
                    it->second.compute_pso = pso;
                } else {
                    pso->Release();
                    pso = it->second.compute_pso;
                }
                if (out_is_fallback) *out_is_fallback = false;
                return pso;
            }
            pso->Release();
        }
        enqueue_compute_pso_on_demand(pso_key);
    }

    fallback_uses_.fetch_add(1, std::memory_order_relaxed);
    if (out_is_fallback) *out_is_fallback = true;
    return get_or_create_fallback_compute_pso();
}

Dx12PipelineManager::PsoHashes Dx12PipelineManager::pso_stage_hashes(uint64_t pso_key) const {
    PsoHashes out{};
    std::lock_guard lk(pso_mtx_);
    const auto it = records_.find(pso_key);
    if (it == records_.end()) return out;
    out.vs_hash = it->second.vs_hash;
    out.ms_hash = it->second.ms_hash;
    out.ps_hash = it->second.ps_hash;
    out.cs_hash = it->second.cs_hash;
    out.valid = true;
    return out;
}

bool Dx12PipelineManager::guest_blend_ds_desc(uint64_t pso_key,
                                              D3D12_BLEND_DESC* out_blend,
                                              D3D12_DEPTH_STENCIL_DESC* out_ds) const {
    std::lock_guard lk(pso_mtx_);
    const auto it = records_.find(pso_key);
    if (it == records_.end()) return false;
    if (out_blend && it->second.has_blend_desc) *out_blend = it->second.guest_blend_desc;
    if (out_ds && it->second.has_ds_desc) *out_ds = it->second.guest_ds_desc;
    return it->second.has_blend_desc || it->second.has_ds_desc;
}

bool Dx12PipelineManager::pso_prefers_rectlist(uint64_t pso_key) const {
    if (pso_key == 0) return false;
    std::lock_guard lk(pso_mtx_);
    const auto it = records_.find(pso_key);
    if (it == records_.end()) return false;
    return it->second.has_hint_rt_sig && it->second.hint_rt_sig.is_rectlist != 0;
}

Dx12PipelineStats Dx12PipelineManager::stats() const {
    Dx12PipelineStats s{};
    s.initialized      = initialized_.load(std::memory_order_relaxed);
    s.library_loaded   = library_loaded_;
    s.worker_count     = static_cast<uint32_t>(workers_.size());
    s.pso_registered   = pso_registered_.load(std::memory_order_relaxed);
    s.pso_gfx_ready    = pso_gfx_ready_.load(std::memory_order_relaxed);
    s.pso_cs_ready     = pso_cs_ready_.load(std::memory_order_relaxed);
    s.pso_mesh_ready   = pso_mesh_ready_.load(std::memory_order_relaxed);
    s.pso_mesh_stubbed = pso_mesh_stubbed_.load(std::memory_order_relaxed);
    s.pso_compiling    = pso_compiling_.load(std::memory_order_relaxed);
    s.pso_failed       = pso_failed_.load(std::memory_order_relaxed);
    s.library_hits     = library_hits_.load(std::memory_order_relaxed);
    s.library_stores   = library_stores_.load(std::memory_order_relaxed);
    s.fallback_uses    = fallback_uses_.load(std::memory_order_relaxed);

    const auto ts = mendoza::shader::DxilTranslator::instance().stats();
    s.dxil_ok         = ts.translated_ok;
    s.dxil_cache_hits = ts.cache_hits;
    s.dxil_failed     = ts.failed;

    s.jobs_deferred        = jobs_deferred_.load(std::memory_order_relaxed);
    s.mega_jobs_isolated   = mega_jobs_isolated_.load(std::memory_order_relaxed);
    s.active_demand_boosts  = active_demand_boosts_.load(std::memory_order_relaxed);
    s.cache_seeded_stages   = cache_seeded_stages_.load(std::memory_order_relaxed);
    s.fast_path_jobs_done   = fast_path_jobs_done_.load(std::memory_order_relaxed);
    s.promoted_compute_psos = promoted_compute_psos_.load(std::memory_order_relaxed);
    s.pso_create_max_us     = pso_create_max_us_.load(std::memory_order_relaxed);
    {
        std::lock_guard lk(latency_mtx_);
        s.dxc_samples        = dxc_sample_count_;
        s.dxc_compile_max_us = dxc_max_us_;
        if (dxc_sample_count_ > 0u) {
            std::array<uint32_t, 512> sorted = dxc_samples_us_;
            std::sort(sorted.begin(), sorted.begin() + dxc_sample_count_);
            s.dxc_compile_p50_us = sorted[dxc_sample_count_ / 2u];
            const uint32_t idx95 = (std::min<uint32_t>)(dxc_sample_count_ - 1u,
                                                        (dxc_sample_count_ * 95u) / 100u);
            s.dxc_compile_p95_us = sorted[idx95];
        }
    }
    return s;
}

} // namespace mendoza::gpu

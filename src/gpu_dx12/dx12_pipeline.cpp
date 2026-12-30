// ============================================================================
//  Mendoza | GTA VI — DX12 Pipeline State & Async DXIL Compilation Manager (M3)
// ============================================================================

#include "dx12_pipeline.h"

#include "audio/bink_video_bridge.h"
#include "dx12_com_wrappers.h"
#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_fetch_attrs_io.h"
#include "dx12_pso_shared.h"
#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/dxil_translator.h"
#include "shader_dxil/isa_cache.h"
#include "shader_dxil/rdna2/rdna2_decoder.h"
#include "shader_dxil/rdna2/rdna2_pso_parser.h"

#include <spdlog/spdlog.h>

#include <psapi.h>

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

constexpr uint32_t kMaxAsyncWorkers        = 10; // R3: #0..#1 isolated Fast-Path, #2..#8 cold DXC pool, #9 dedicated giant worker
constexpr uint32_t kFastPathWorkerCount    = 2;
constexpr uint32_t kMaxPendingJobs         = 16384;
constexpr uint32_t kMaxEagerGfxCsJobs      = 32;
constexpr uint32_t kMaxCachedEagerJobs     = 2048;
constexpr size_t   kMaxEagerGfxCsCodeBytes = 4096u;
constexpr uint32_t kMaxEagerMeshJobs       = 2;
constexpr size_t   kMaxEagerMeshCodeBytes  = 8192u;
constexpr size_t   kFastLaneMaxCodeBytes   = 2048u;
/// R13 lane bands (total RDNA2 bytes of the stages that still need lifting).
constexpr size_t   kWorkerSmallBandBytes   = 4096u;   // light workers
constexpr size_t   kWorkerMediumBandBytes  = 24576u;  // medium workers
/// R3 Bloque 0.1: threshold (in RDNA2 bytes of a pending uncached stage) aligned with
/// kGiantHlslBytes (320 KB HLSL in dxil_compiler.cpp). Any stage >= 4096 B RDNA2 (or
/// dynamically discovered to expand to >= 320 KB HLSL) is strictly isolated to 1
/// dedicated giant worker (#9) so cold workers (#2..#8) never stall on g_giant_shader_mtx.
constexpr size_t   kMegaStageBytesThreshold = 4096u;
constexpr uint32_t kGiantWorkerIdx          = 9u;
constexpr uint32_t kMaxMegaWhileFastPending = 1u;
constexpr uint32_t kMaxMegaWhenNoFast       = 1u;
/// R3c Bloque 1: DXIL bytecode thresholds for native PSO variants (decoupled from cold DXC).
constexpr uint32_t kGiantVariantDxilBytes      = 256u * 1024u;
constexpr uint32_t kMegaVariantDxilBytes       = 1024u * 1024u;
constexpr uint32_t kTurboLightVariantMaxWorker = 10u;    // #0..#9 drain light variants in parallel during Mode A
constexpr uint32_t kLiveLightVariantMaxWorker  = 4u;     // #0..#3 outside Mode A when cold DXIL == 0
constexpr uint32_t kTurboMaxGiantVariants      = 4u;     // up to 4 giant variants (256 KB..1 MB) in parallel
constexpr uint32_t kTurboMaxMegaVariants       = 2u;     // up to 2 mega variants (>= 1 MB) in parallel under RAM cap
constexpr uint32_t kTurboMaxGiantDxcSlots      = 3u;     // cap giant DXC slots on 24 GB host to avoid RSS > 16 GB
constexpr uint64_t kRamSoftCapMb               = 13312u; // R3c.1 H3: full parallel variants below 13 GB PrivateUsage
constexpr uint64_t kRamHardCapMb               = 14336u; // R3c.1 H3: throttle above 14 GB (strict hardware cap 16384 MB)
constexpr uint64_t kRamAvailPhysFloorMb        = 2048u;  // 2 GB host physical RAM headroom on 24 GB machine

void query_process_memory_mb(uint64_t& out_priv_mb, uint64_t& out_rss_mb, uint64_t& out_avail_phys_mb) {
    out_priv_mb = 0u;
    out_rss_mb = 0u;
    out_avail_phys_mb = 8192u;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                sizeof(pmc))) {
        out_priv_mb = static_cast<uint64_t>(pmc.PrivateUsage) / (1024ULL * 1024ULL);
        out_rss_mb  = static_cast<uint64_t>(pmc.WorkingSetSize) / (1024ULL * 1024ULL);
    }
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        out_avail_phys_mb = static_cast<uint64_t>(ms.ullAvailPhys) / (1024ULL * 1024ULL);
    }
}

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

std::wstring make_lib_key_w(const char* prefix, uint64_t a, uint64_t b, uint64_t c = 0u) {
    return pso_shared::make_lib_key_w(prefix, a, b, c);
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
                          uint64_t& out_hash,
                          std::vector<Rdna2FetchAttr>* out_fetch_attrs = nullptr) {
    if (!src.code_ptr || src.code_size < 4 || src.code_size > (4u * 1024u * 1024u)) {
        return false;
    }
    if (!com_is_mem_readable(src.code_ptr, src.code_size)) return false;
    const auto* bytes = static_cast<const uint8_t*>(src.code_ptr);
    out_code.assign(bytes, bytes + src.code_size);
    if (out_fetch_attrs) {
        *out_fetch_attrs = src.fetch_attrs;
    }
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

D3D12_COMPARISON_FUNC amd_cmp_func_to_d3d12(uint32_t v) {
    // RDNA2 DB_DEPTH_CONTROL ZFUNC / STENCILFUNC / STENCILFUNC_BF (3 bits):
    // 0->NEVER, 1->LESS, 2->EQUAL, 3->LESS_EQUAL, 4->GREATER, 5->NOT_EQUAL, 6->GREATER_EQUAL, 7->ALWAYS
    return static_cast<D3D12_COMPARISON_FUNC>((v & 0x7u) + 1u);
}

D3D12_STENCIL_OP amd_stencil_op_to_d3d12(uint32_t v) {
    switch (v & 0xFu) {
        case 0u: return D3D12_STENCIL_OP_KEEP;
        case 1u: return D3D12_STENCIL_OP_ZERO;
        case 3u: return D3D12_STENCIL_OP_REPLACE; // STENCIL_REPLACE_TEST
        case 4u: return D3D12_STENCIL_OP_REPLACE; // STENCIL_REPLACE_OP
        case 5u: return D3D12_STENCIL_OP_INCR_SAT;
        case 6u: return D3D12_STENCIL_OP_DECR_SAT;
        case 7u: return D3D12_STENCIL_OP_INVERT;
        case 8u: return D3D12_STENCIL_OP_INCR;
        case 9u: return D3D12_STENCIL_OP_DECR;
        default: return D3D12_STENCIL_OP_KEEP;
    }
}

// Locate the fixed RDNA2 state anchor (0x060201BC) inside an Xbox Scarlett 0x4005D800 state blob.
// Empirically verified across Graphics (anchor at +0x74) and Mesh (anchor at +0xC8, +0x54 delta):
//   anchor+0x00: 0x060201BC
//   anchor+0x04: CB_TARGET_MASK (4 bits per RT)
//   anchor+0x44: DB_DEPTH_CONTROL
//   anchor+0x48: DB_STENCIL_CONTROL
//   anchor+0x4C: DB_STENCILREFMASK (ReadMask=[15:8], WriteMask=[23:16])
//   anchor+0x5C..+0x78: CB_BLEND0_CONTROL..CB_BLEND7_CONTROL
bool find_xbox_rdna2_state_blob(const void* pDesc, const uint32_t*& out_dw, size_t& out_anchor_idx, size_t& out_dw_count) {
    out_dw = nullptr;
    out_anchor_idx = 0u;
    out_dw_count = 0u;
    if (!pDesc || !com_is_mem_readable(pDesc, 24u)) return false;
    const auto* qw = reinterpret_cast<const uint64_t*>(pDesc);
    const uint64_t blob_ptr = qw[1];
    const uint64_t blob_sz  = qw[2];
    if (blob_ptr < 0x10000ULL || blob_sz < 0x100u || blob_sz > 0x400u) return false;
    const auto* dw = reinterpret_cast<const uint32_t*>(blob_ptr);
    if (!com_is_mem_readable(dw, static_cast<size_t>(blob_sz))) return false;
    if ((dw[0] & 0xFFFFFF00u) != 0x4005D800u) return false;

    const size_t n_dw = static_cast<size_t>(blob_sz / 4u);
    constexpr uint32_t kAnchorMagic = 0x060201BCu;
    // Fast checks at verified Graphics (+0x74) and Mesh (+0xC8) anchor positions first.
    if ((0x74u / 4u) + (0x7Cu / 4u) <= n_dw && dw[0x74u / 4u] == kAnchorMagic) {
        out_dw = dw;
        out_anchor_idx = 0x74u / 4u;
        out_dw_count = n_dw;
        return true;
    }
    if ((0xC8u / 4u) + (0x7Cu / 4u) <= n_dw && dw[0xC8u / 4u] == kAnchorMagic) {
        out_dw = dw;
        out_anchor_idx = 0xC8u / 4u;
        out_dw_count = n_dw;
        return true;
    }
    for (size_t i = 0x40u / 4u; i + (0x7Cu / 4u) <= n_dw; ++i) {
        if (dw[i] == kAnchorMagic) {
            out_dw = dw;
            out_anchor_idx = i;
            out_dw_count = n_dw;
            return true;
        }
    }
    return false;
}

// Extract D3D12_BLEND_DESC from Xbox Scarlett precompiled graphics/mesh PSO state blob (q[1]/q[2]).
bool try_extract_xbox_rdna2_blend(const void* pDesc, D3D12_BLEND_DESC& out_blend, bool& out_has_blend) {
    const uint32_t* dw = nullptr;
    size_t anchor = 0u;
    size_t n_dw = 0u;
    if (!find_xbox_rdna2_state_blob(pDesc, dw, anchor, n_dw)) return false;

    const uint32_t cb_target_mask = dw[anchor + (0x04u / 4u)];
    uint32_t cb_blend[8]{};
    for (uint32_t i = 0; i < 8u; ++i) {
        cb_blend[i] = dw[anchor + (0x5Cu / 4u) + i];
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

// Extract D3D12_DEPTH_STENCIL_DESC from Xbox Scarlett 0x4005D800 state blob.
// Empirically verified across 29 live PSOs (Groups A/B/C: Depth-only, UI/No-DSV, GBuf0 MRT+DSV):
//   anchor+0x44: DB_DEPTH_CONTROL (SE=bit0, ZE=bit1, ZW=bit2, DBE=bit3, ZFUNC=[6:4], BF=bit7, SF=[10:8], SFB=[22:20])
//   anchor+0x48: DB_STENCIL_CONTROL (FAIL=[3:0], ZPASS=[7:4], ZFAIL=[11:8], BF_FAIL=[15:12], BF_ZPASS=[19:16], BF_ZFAIL=[23:20])
//   anchor+0x4C: DB_STENCILREFMASK (ReadMask=[15:8], WriteMask=[23:16])
bool try_extract_xbox_rdna2_depth_stencil(const void* pDesc, D3D12_DEPTH_STENCIL_DESC& out_ds, bool& out_has_ds, uint32_t* out_raw_db3 = nullptr) {
    const uint32_t* dw = nullptr;
    size_t anchor = 0u;
    size_t n_dw = 0u;
    if (!find_xbox_rdna2_state_blob(pDesc, dw, anchor, n_dw)) return false;

    const uint32_t db_depth_ctrl   = dw[anchor + (0x44u / 4u)];
    const uint32_t db_stencil_ctrl = dw[anchor + (0x48u / 4u)];
    const uint32_t db_stencil_mask = dw[anchor + (0x4Cu / 4u)];
    if (out_raw_db3) {
        out_raw_db3[0] = db_depth_ctrl;
        out_raw_db3[1] = db_stencil_ctrl;
        out_raw_db3[2] = db_stencil_mask;
    }

    D3D12_DEPTH_STENCIL_DESC ds{};
    const bool stencil_en = (db_depth_ctrl & 0x01u) != 0u;
    const bool z_en       = (db_depth_ctrl & 0x02u) != 0u;
    const bool z_write    = (db_depth_ctrl & 0x04u) != 0u;
    const uint32_t z_func = (db_depth_ctrl >> 4u) & 0x07u;
    const bool bf_en      = (db_depth_ctrl & 0x80u) != 0u;
    const uint32_t s_func = (db_depth_ctrl >> 8u) & 0x07u;
    const uint32_t sb_func = bf_en ? ((db_depth_ctrl >> 20u) & 0x07u) : s_func;

    ds.DepthEnable    = z_en ? TRUE : FALSE;
    ds.DepthWriteMask = (z_en && z_write) ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc      = z_en ? amd_cmp_func_to_d3d12(z_func) : D3D12_COMPARISON_FUNC_ALWAYS;

    ds.StencilEnable    = stencil_en ? TRUE : FALSE;
    ds.StencilReadMask  = static_cast<UINT8>((db_stencil_mask >> 8u) & 0xFFu);
    ds.StencilWriteMask = static_cast<UINT8>((db_stencil_mask >> 16u) & 0xFFu);

    ds.FrontFace.StencilFailOp      = amd_stencil_op_to_d3d12((db_stencil_ctrl >> 0u) & 0xFu);
    ds.FrontFace.StencilPassOp      = amd_stencil_op_to_d3d12((db_stencil_ctrl >> 4u) & 0xFu);
    ds.FrontFace.StencilDepthFailOp = amd_stencil_op_to_d3d12((db_stencil_ctrl >> 8u) & 0xFu);
    ds.FrontFace.StencilFunc        = amd_cmp_func_to_d3d12(s_func);

    if (bf_en) {
        ds.BackFace.StencilFailOp      = amd_stencil_op_to_d3d12((db_stencil_ctrl >> 12u) & 0xFu);
        ds.BackFace.StencilPassOp      = amd_stencil_op_to_d3d12((db_stencil_ctrl >> 16u) & 0xFu);
        ds.BackFace.StencilDepthFailOp = amd_stencil_op_to_d3d12((db_stencil_ctrl >> 20u) & 0xFu);
        ds.BackFace.StencilFunc        = amd_cmp_func_to_d3d12(sb_func);
    } else {
        ds.BackFace = ds.FrontFace;
    }

    out_ds = ds;
    out_has_ds = true;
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
        pso_shared::is_valid_rt_sig_hint(static_cast<uint8_t>(gd->NumRenderTargets),
                                         static_cast<uint8_t>(gd->PrimitiveTopologyType),
                                         gd->RTVFormats,
                                         gd->DSVFormat)) {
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

static_assert(sizeof(GraphicsRtSignature) == sizeof(pso_shared::CanonicalRtSignature),
              "GraphicsRtSignature size mismatch with CanonicalRtSignature");
static_assert(offsetof(GraphicsRtSignature, num_rtvs) == offsetof(pso_shared::CanonicalRtSignature, num_rtvs));
static_assert(offsetof(GraphicsRtSignature, topo_type) == offsetof(pso_shared::CanonicalRtSignature, topo_type));
static_assert(offsetof(GraphicsRtSignature, sample_count) == offsetof(pso_shared::CanonicalRtSignature, sample_count));
static_assert(offsetof(GraphicsRtSignature, is_rectlist) == offsetof(pso_shared::CanonicalRtSignature, is_rectlist));
static_assert(offsetof(GraphicsRtSignature, rtv_formats) == offsetof(pso_shared::CanonicalRtSignature, rtv_formats));
static_assert(offsetof(GraphicsRtSignature, dsv_format) == offsetof(pso_shared::CanonicalRtSignature, dsv_format));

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
        case DXGI_FORMAT_A8_UNORM:              return DXGI_FORMAT_A8_UNORM;
        case DXGI_FORMAT_B5G6R5_UNORM:          return DXGI_FORMAT_B5G6R5_UNORM;
        case DXGI_FORMAT_B5G5R5A1_UNORM:        return DXGI_FORMAT_B5G5R5A1_UNORM;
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
    library_path_          = cache_dir_ / "dx12_pipeline_library.bin";
    library_abi_path_      = cache_dir_ / "dx12_pipeline_library.abi";
    library_stamp_path_    = cache_dir_ / "dx12_pipeline_library.stamp";
    runtime_variants_path_ = cache_dir_ / "runtime_pso_variants.bin";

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

    // R3 Bloque 1.1: initialize immutable RDNA2 ISA cache (%LOCALAPPDATA%\Mendoza\GTA_VI\isa_cache)
    mendoza::shader::IsaCache::instance().initialize();
    manifest_path_ = mendoza::shader::IsaCache::instance().root_dir() / "pso_manifest.bin";

    load_pipeline_library();
    seed_completed_stages_from_disk();
    load_manifest_hints_from_disk();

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

    const bool debug_layer_on = Dx12ContextManager::instance().ctx().debug_layer_enabled;
    constexpr DWORD kShutdownWorkerWaitMs = 2000u;

    {
        std::lock_guard lk(queue_mtx_);
        stop_workers_ = true;
        priority_jobs_.clear();
        jobs_.clear();
        variant_jobs_.clear();
        pso_compiling_.store(0, std::memory_order_relaxed);
        pso_compiling_cold_.store(0, std::memory_order_relaxed);
        pso_compiling_cached_.store(0, std::memory_order_relaxed);
        variant_compiling_.store(0, std::memory_order_relaxed);
        bink_intro_seen_.store(false, std::memory_order_relaxed);
        bink_intro_finished_.store(false, std::memory_order_relaxed);
        proactive_prewarm_triggered_.store(false, std::memory_order_relaxed);
        completed_stage_hashes_.clear();
        job_demand_.clear();
        queue_inflight_stages_.clear();
        known_giant_stages_.clear();
        mega_slots_active_ = 0u;
        ++queue_epoch_;
    }
    queue_cv_.notify_all();

    bool all_workers_joined = true;
    if (!workers_.empty()) {
        const DWORD wr = WaitForMultipleObjects(
            static_cast<DWORD>(workers_.size()), workers_.data(), TRUE, kShutdownWorkerWaitMs);
        all_workers_joined = (wr == WAIT_OBJECT_0);
        if (all_workers_joined) {
            for (HANDLE h : workers_) {
                if (h) CloseHandle(h);
            }
            workers_.clear();
        } else {
            spdlog::warn("[Dx12Pipeline] Worker shutdown wait hit {} ms (wr=0x{:08X}); saving caches and exiting fast",
                         kShutdownWorkerWaitMs, static_cast<unsigned long>(wr));
        }
    }

    if (Dx12ContextManager::instance().device_lost_count() == 0u && all_workers_joined && debug_layer_on) {
        Dx12ContextManager::instance().wait_for_gpu_idle();
    }

    // Flush runtime variants + pipeline library atomically under lib_mtx_ right away.
    // Set fast_exit_after_shutdown_ beforehand so save_pipeline_library() skips
    // remapping the serialized library right before TerminateProcess(0).
    if (!debug_layer_on) {
        fast_exit_after_shutdown_.store(true, std::memory_order_release);
    }
    save_pipeline_library();
    mendoza::shader::IsaCache::instance().shutdown();

    if (!debug_layer_on) {
        // Fast exit: avoid multi-second NVIDIA driver COM teardown of thousands of PSOs
        // and DXC worker destruction. DebugLayer=ON still performs full teardown below.
        const auto st = stats();
        spdlog::info("[Dx12Pipeline] Fast shutdown complete (joined={}, registered={}, gfx_ready={}, cs_ready={}, mesh_ready={}, lib_hits={}, lib_stores={}, fallbacks={})",
                     all_workers_joined, st.pso_registered, st.pso_gfx_ready, st.pso_cs_ready,
                     st.pso_mesh_ready, st.library_hits, st.library_stores, st.fallback_uses);
        return;
    }

    if (!all_workers_joined) {
        WaitForMultipleObjects(static_cast<DWORD>(workers_.size()), workers_.data(), TRUE, 15000);
        for (HANDLE h : workers_) {
            if (h) CloseHandle(h);
        }
        workers_.clear();
    }

    Dx12ContextManager::instance().wait_for_gpu_idle();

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
        raw_stage_fetch_attrs_.clear();
        manifest_rt_hints_.clear();
        manifest_promoted_cs_.clear();
        manifest_promoted_vs_to_cs_.clear();
        manifest_pso_keys_.clear();
        {
            std::lock_guard ilk(isa_persist_mtx_);
            pending_isa_persist_.clear();
            isa_persist_queued_.clear();
        }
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
        unmap_pipeline_library_locked();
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
    bool is_new_record = false;
    bool use_manifest_hint = false;
    GraphicsRtSignature manifest_hint{};
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end()) {
            is_new_record = true;
            // Cache deduplicated raw RDNA2 payloads by hash so deferred PSOs can compile on demand
            // without duplicating ~11k Mesh shader bytecodes into the worker queue during boot.
            auto store_raw = [&](const StagePayload& sp) {
                if (sp.hash != 0u && !sp.rdna2_code.empty()) {
                    raw_stage_code_.try_emplace(sp.hash, sp.rdna2_code);
                    if (!sp.fetch_attrs.empty()) {
                        raw_stage_fetch_attrs_.try_emplace(sp.hash, sp.fetch_attrs);
                    }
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
            } else if (auto mhit = manifest_rt_hints_.find(pso_key); mhit != manifest_rt_hints_.end()) {
                rec.has_hint_rt_sig = true;
                rec.hint_rt_sig     = mhit->second;
                use_manifest_hint   = true;
                manifest_hint       = mhit->second;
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
            // R3b Bloque 1: After the Bink2 4K intro finishes, proactively enqueue any newly
            // registered PSO known from pso_manifest.bin so it compiles during Onboarding/menus.
            if (!should_enqueue && bink_intro_finished_.load(std::memory_order_acquire) &&
                manifest_pso_keys_.find(pso_key) != manifest_pso_keys_.end()) {
                should_enqueue = true;
            }
        }
    }

    // R3 Bloque 1.1: RDNA2 ISA blobs and PSO manifest entries are persisted off-thread inside
    // process_job() (and on VS->CS promotion) so the game thread never stalls on 20k+ unused boot PSOs.
    (void)is_new_record;
    (void)blend_h;
    (void)ds_h;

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
                const size_t rem_cost =
                    pending_stage_cost(1u, vs.hash, vs.rdna2_code.size(), completed_stage_hashes_) +
                    pending_stage_cost(4u, ms.hash, ms.rdna2_code.size(), completed_stage_hashes_) +
                    pending_stage_cost(2u, ps.hash, ps.rdna2_code.size(), completed_stage_hashes_) +
                    pending_stage_cost(3u, cs.hash, cs.rdna2_code.size(), completed_stage_hashes_);
                CompileJob job{};
                job.pso_key     = pso_key;
                job.is_compute  = is_compute;
                job.is_mesh     = is_mesh;
                job.is_cold_job = (rem_cost > 0u);
                if (hint_rt_sig && (hint_rt_sig->num_rtvs > 0 ||
                                    hint_rt_sig->dsv_format != DXGI_FORMAT_UNKNOWN ||
                                    hint_rt_sig->is_rectlist != 0)) {
                    job.has_hint_rt_sig = true;
                    job.hint_rt_sig     = *hint_rt_sig;
                } else if (use_manifest_hint) {
                    job.has_hint_rt_sig = true;
                    job.hint_rt_sig     = manifest_hint;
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
            {
                std::lock_guard ilk(isa_persist_mtx_);
                if (vs.hash != 0u && !vs.rdna2_code.empty()) queue_stage_isa_persist_locked(1u, vs.hash);
                if (ms.hash != 0u && !ms.rdna2_code.empty()) queue_stage_isa_persist_locked(4u, ms.hash);
                if (ps.hash != 0u && !ps.rdna2_code.empty()) queue_stage_isa_persist_locked(2u, ps.hash);
                if (cs.hash != 0u && !cs.rdna2_code.empty()) queue_stage_isa_persist_locked(3u, cs.hash);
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
        safe_copy_xbox_stage(xinfo.vs, vs.rdna2_code, vs.hash, &vs.fetch_attrs);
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
            uint32_t raw_db3[3]{};
            const bool got_xbox_blend = try_extract_xbox_rdna2_blend(pDesc, blend_desc, has_blend);
            const bool got_xbox_ds    = try_extract_xbox_rdna2_depth_stencil(pDesc, ds_desc, has_ds, raw_db3);
            if (!got_xbox_blend && !got_xbox_ds && !is_stream_desc) {
                try_extract_std_graphics_blend_and_hint(pDesc, blend_desc, has_blend, &hint_sig, &has_hint, &ds_desc, &has_ds);
            }
            return commit_stage_registration(is_compute, is_mesh, vs, ms, ps, cs,
                                             has_hint ? &hint_sig : nullptr,
                                             has_blend ? &blend_desc : nullptr,
                                             has_ds ? &ds_desc : nullptr);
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
            safe_copy_xbox_stage(xinfo.vs, vs.rdna2_code, vs.hash, &vs.fetch_attrs);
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
                uint32_t raw_db3[3]{};
                const bool got_xbox_blend = try_extract_xbox_rdna2_blend(reinterpret_cast<const void*>(cand), blend_desc, has_blend);
                const bool got_xbox_ds    = try_extract_xbox_rdna2_depth_stencil(reinterpret_cast<const void*>(cand), ds_desc, has_ds, raw_db3);
                if (!got_xbox_blend && !got_xbox_ds) {
                    try_extract_std_graphics_blend_and_hint(reinterpret_cast<const void*>(cand),
                                                            blend_desc, has_blend, &hint_sig, &has_hint,
                                                            &ds_desc, &has_ds);
                }
                return commit_stage_registration(xinfo.is_compute, is_mesh, vs, ms, ps, cs,
                                                 has_hint ? &hint_sig : nullptr,
                                                 has_blend ? &blend_desc : nullptr,
                                                 has_ds ? &ds_desc : nullptr);
            }
            return commit_stage_registration(xinfo.is_compute, is_mesh, vs, ms, ps, cs,
                                             has_hint ? &hint_sig : nullptr,
                                             has_blend ? &blend_desc : nullptr,
                                             has_ds ? &ds_desc : nullptr);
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
            return commit_stage_registration(true, false, vs, ms, ps, cs);
        }
        // R2d Bloque 2: general rule — if CreateComputePSO received an Xbox native descriptor
        // whose single executable stage was classified as VS (no MS/PS/CS), promote it to Compute.
        if (xinfo.vs.code_ptr && !xinfo.ms.code_ptr && !xinfo.ps.code_ptr) {
            XboxShaderStageInfo promoted = xinfo.vs;
            promoted.stage = ShaderStage::Compute;
            promoted.fetch_attrs.clear();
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
    if (bink_active) {
        bink_intro_seen_.store(true, std::memory_order_release);
    }
    const bool prev_bink = last_present_bink_.exchange(bink_active, std::memory_order_acq_rel);
    if (prev_bink && !bink_active) {
        // Bink2 4K finished: unlock proactive post-logo prewarming during Onboarding/menus
        // (R3c.1 H3: no mid-session library flush here — only on ModeA EXIT and shutdown()).
        bink_intro_finished_.store(true, std::memory_order_release);
        if (!proactive_prewarm_triggered_.exchange(true, std::memory_order_acq_rel)) {
            trigger_proactive_prewarm_from_manifest();
        }
        queue_cv_.notify_all();
        return;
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
    // v0.12 Fase 3 Bloque 3: rate-limited warn (max 16 lines) when cold DXC is paused.
    static std::atomic<uint64_t> s_cold_throttle_logs{0};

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
        if (worker_idx == 0u) {
            drain_isa_persist_batch(16u);
        }

        // R3c.1 H3: Save dx12_pipeline_library.bin ONLY when explicitly requested on ModeA EXIT
        // (and once in shutdown()). No periodic 300-frame or dirty>=64 flushes.
        const bool in_mode_a_now = gate_turbo_active_.load(std::memory_order_acquire);
        if (!bink_busy && !in_mode_a_now && Dx12ContextManager::instance().device_lost_count() == 0u) {
            static std::atomic<bool> s_flush_busy{false};
            const uint64_t dirty = dirty_stores_pending_.load(std::memory_order_relaxed);
            if (dirty > 0u && async_flush_requested_.load(std::memory_order_acquire) &&
                !s_flush_busy.exchange(true, std::memory_order_acq_rel)) {
                async_flush_requested_.store(false, std::memory_order_release);
                save_pipeline_library();
                s_flush_busy.store(false, std::memory_order_release);
            }
        }

        if (Dx12ContextManager::instance().device_lost_count() > 0u) {
            std::unique_lock lk(queue_mtx_);
            if (stop_workers_) break;
            queue_cv_.wait_for(lk, std::chrono::milliseconds(50), [&] { return stop_workers_; });
            if (stop_workers_) break;
            continue;
        }

        CompileJob job{};
        struct PendingVariant {
            uint64_t            pso_key    = 0;
            GraphicsRtSignature rt_sig{};
            bool                is_compute = false;
            bool                is_giant   = false;
            bool                is_mega    = false;
            bool                active     = false;
        };
        PendingVariant vjob{};
        bool acquired_mega_slot = false;
        bool picked_fast_path = false;
        bool picked_cold_dxc = false;
        bool cold_throttled_now = false;
        uint64_t claimed_stages[4]{0u, 0u, 0u, 0u};
        uint32_t claimed_stage_count = 0u;
        uint64_t proc_priv_mb = 0u;
        uint64_t proc_rss_mb = 0u;
        uint64_t avail_phys_mb = 8192u;
        query_process_memory_mb(proc_priv_mb, proc_rss_mb, avail_phys_mb);
        {
            std::unique_lock lk(queue_mtx_);
            bool gate_turbo = gate_turbo_active_.load(std::memory_order_acquire);
            // Keep compilation workers strictly below NORMAL priority even during Mode A Turbo so
            // PresentX (UI mini-loop), DWM and NVIDIA command submission never starve or time out.
            SetThreadPriority(GetCurrentThread(),
                              is_fast_path_worker ? THREAD_PRIORITY_BELOW_NORMAL : THREAD_PRIORITY_LOWEST);
            const bool prefer_compute = (worker_idx == 1u || worker_idx == 4u ||
                                         worker_idx == 6u || worker_idx == 8u ||
                                         worker_idx == kGiantWorkerIdx);
            const bool is_giant_worker = (worker_idx == kGiantWorkerIdx);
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
            auto job_has_known_giant_stage = [&](const CompileJob& j) -> bool {
                auto chk = [&](uint32_t kind, const StagePayload& sp) -> bool {
                    if (sp.hash == 0u || sp.rdna2_code.empty()) return false;
                    const uint64_t sk = make_stage_cache_key(kind, sp.hash);
                    if (completed_stage_hashes_.find(sk) != completed_stage_hashes_.end()) return false;
                    return known_giant_stages_.find(sk) != known_giant_stages_.end();
                };
                return chk(1u, j.vs) || chk(4u, j.ms) || chk(2u, j.ps) || chk(3u, j.cs);
            };
            auto job_is_mega = [&](const CompileJob& j) -> bool {
                return job_max_pending_stage(j) >= kMegaStageBytesThreshold || job_has_known_giant_stage(j);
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
            auto can_take_variants_now = [&](bool turbo_now, bool& out_light, bool& out_giant,
                                             uint32_t& out_giant_limit, uint32_t& out_mega_limit) {
                // R3c Bloque 1: Decouple native PSO creation (cold DXIL == 0) from DXC throttles.
                // Enforce strict PrivateUsage <= 16384 MB hardware cap while saturating CPU cores.
                const bool ram_hard    = (proc_priv_mb >= kRamHardCapMb) || (avail_phys_mb < 1536u);
                const bool ram_soft_ok = (proc_priv_mb < kRamSoftCapMb) && (avail_phys_mb >= kRamAvailPhysFloorMb);
                const bool no_cold_dxil = (priority_jobs_.empty() && jobs_.empty());
                if (turbo_now) {
                    out_giant_limit = ram_hard ? 1u : (ram_soft_ok ? kTurboMaxGiantVariants : 2u);
                    out_mega_limit  = ram_hard ? 1u : (ram_soft_ok ? kTurboMaxMegaVariants : 1u);
                    out_light       = is_fast_path_worker ||
                                      (!ram_hard && worker_idx < kTurboLightVariantMaxWorker) ||
                                      (ram_hard && worker_idx < 4u);
                    out_giant       = !ram_hard || is_fast_path_worker || worker_idx >= (kGiantWorkerIdx - 1u);
                } else {
                    out_giant_limit = (!ram_hard && no_cold_dxil) ? 2u : 1u;
                    out_mega_limit  = 1u;
                    out_light       = is_fast_path_worker ||
                                      (no_cold_dxil && !ram_hard && worker_idx < kLiveLightVariantMaxWorker);
                    out_giant       = is_fast_path_worker || (no_cold_dxil && !ram_hard && worker_idx == kGiantWorkerIdx);
                }
            };
            auto has_runnable_variant = [&](bool turbo_now) -> bool {
                if (variant_jobs_.empty()) return false;
                bool can_light = false, can_giant = false;
                uint32_t giant_lim = 1u, mega_lim = 1u;
                can_take_variants_now(turbo_now, can_light, can_giant, giant_lim, mega_lim);
                if (!can_light && !can_giant) return false;
                for (const auto& pv : variant_jobs_) {
                    const bool g = (pv.dxil_bytes >= kGiantVariantDxilBytes);
                    const bool m = (pv.dxil_bytes >= kMegaVariantDxilBytes);
                    if (!g && can_light) return true;
                    if (m && can_giant && mega_variant_active_ < mega_lim && giant_variant_active_ < giant_lim) return true;
                    if (g && !m && can_giant && giant_variant_active_ < giant_lim) return true;
                }
                return false;
            };
            // v0.12 Fase 3 Bloque 3: cold DXC gates (cost > 0). Fast-Path and cost==0 work
            // are never blocked by RAM thresholds.
            //  - > 14600 MB: pause NEW cold DXC jobs (leaves headroom under 16384 MB).
            //  - > 13600 MB: at most ONE light cold worker (worker_idx == 2), no mega/giant.
            constexpr uint32_t kColdLightWorkerIdx = 2u;
            auto cold_blocked_for = [&](uint64_t priv_mb, uint64_t avail_mb) -> bool {
                const bool paused = (priv_mb > 14600u) || (avail_mb < 2048u);
                cold_dxc_throttled_.store(paused, std::memory_order_relaxed);
                const bool light_only = (priv_mb > 13600u);
                return paused || (light_only && worker_idx != kColdLightWorkerIdx);
            };
            auto has_work = [&]() -> bool {
                const bool turbo_now = gate_turbo_active_.load(std::memory_order_acquire);
                if (is_fast_path_worker) {
                    if (has_runnable_variant(turbo_now)) return true;
                    if (has_zero_cost_job(priority_jobs_)) return true;
                    return has_zero_cost_job(jobs_);
                }
                if (has_runnable_variant(turbo_now)) return true;
                if (cold_blocked_for(proc_priv_mb, avail_phys_mb)) {
                    // Cold DXC throttled: only cached (cost==0) jobs may run.
                    return has_zero_cost_job(priority_jobs_) || has_zero_cost_job(jobs_);
                }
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
                // Bounded wait so memory telemetry (and cold DXC throttle) is re-evaluated
                // periodically even when the queue does not change.
                queue_cv_.wait_for(lk, std::chrono::milliseconds(500), [&] {
                    return stop_workers_ || has_work() ||
                           (worker_idx == 0u && async_flush_requested_.load(std::memory_order_acquire));
                });
            }
            if (stop_workers_) break;

            if (Dx12ContextManager::instance().device_lost_count() > 0u) {
                lk.unlock();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            // Refresh gate_turbo & memory telemetry after waking up from wait() ALWAYS
            // (both inside and outside ModeA so 3D online compiles never exceed 16384 MB).
            gate_turbo = gate_turbo_active_.load(std::memory_order_acquire);
            {
                lk.unlock();
                query_process_memory_mb(proc_priv_mb, proc_rss_mb, avail_phys_mb);
                lk.lock();
                if (stop_workers_) break;
                gate_turbo = gate_turbo_active_.load(std::memory_order_acquire);
            }
            // v0.12 Fase 3 Bloque 3: differentiated memory control per work class.
            // ELIMINATED the old blind `proc_priv_mb >= 15360 -> sleep+continue` cut that froze
            // ALL 10 workers (including Fast-Path variant/PSO materialization and cost==0 jobs)
            // during 3D while PrivateUsage sat at 15.3-15.6 GB.
            //  - Fast-Path (workers 0..1) and any cost==0 work: ALWAYS allowed to run, so
            //    variant_jobs_ and Load*Pipeline drains continuously in [EN VIVO].
            //  - Cold DXC (cost > 0): >13600 MB -> only 1 light worker at a time (no mega);
            //    >14600 MB -> pause new cold DXC jobs entirely (still honoring stop_workers_).
            const bool ram_hard_now = (proc_priv_mb >= 13312u) || (avail_phys_mb < 3072u);
            const bool cold_dxc_paused = (proc_priv_mb > 14600u) || (avail_phys_mb < 2048u);
            const bool cold_dxc_light_only = (proc_priv_mb > 13600u);
            if (!is_fast_path_worker && cold_dxc_paused &&
                s_cold_throttle_logs.fetch_add(1, std::memory_order_relaxed) < 16u) {
                spdlog::warn("[Dx12Pipeline] Cold DXC throttled (priv={} MB avail={} MB); Fast-Path still draining",
                              static_cast<unsigned long long>(proc_priv_mb),
                              static_cast<unsigned long long>(avail_phys_mb));
            }
            const bool ram_soft_now = (proc_priv_mb < 11264u) && (avail_phys_mb >= 4096u);
            // Cold DXC gates (cost > 0): never block Fast-Path or cost == 0 work.
            //  - > 14600 MB or avail < 2048 MB: pause NEW cold DXC jobs (only_zero_cost selection).
            //  - > 13600 MB: at most ONE light cold worker (worker_idx == 2), no mega/giant shaders.
            const bool cold_blocked = cold_blocked_for(proc_priv_mb, avail_phys_mb);
            cold_throttled_now = cold_blocked;
            const bool cold_allow_mega = !cold_dxc_paused && !cold_dxc_light_only;
            const bool allow_mega = (is_giant_worker || (gate_turbo && !ram_hard_now)) && cold_allow_mega;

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
            const uint32_t mega_limit = gate_turbo
                ? (ram_hard_now ? 1u : (ram_soft_now ? kTurboMaxGiantDxcSlots : 2u))
                : (has_ready_fast_job(priority_jobs_) ? kMaxMegaWhileFastPending : kMaxMegaWhenNoFast);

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

            // 1) Async variant creation (R3c Bloque 1):
            //    - Decoupled from DXC throttles when DXIL is cached: up to 10 light workers,
            //      up to 4 giant variants (256 KB..1 MB) and up to 2 mega variants (>= 1 MB)
            //      in parallel under strict PrivateUsage <= 16384 MB hardware cap.
            if (!variant_jobs_.empty()) {
                bool can_light = false, can_giant = false;
                uint32_t giant_lim = 1u, mega_lim = 1u;
                can_take_variants_now(gate_turbo, can_light, can_giant, giant_lim, mega_lim);
                const bool cold_has_dxil = (!is_fast_path_worker && (!priority_jobs_.empty() || !jobs_.empty()));
                if ((can_light || can_giant) && !cold_has_dxil) {
                    size_t best_light_vi = SIZE_MAX;
                    uint8_t best_light_vp = 0u;
                    uint32_t best_light_sz = UINT32_MAX;
                    size_t best_giant_vi = SIZE_MAX;
                    uint32_t best_giant_sz = UINT32_MAX;
                    uint8_t best_giant_vp = 0u;
                    bool best_giant_is_mega = false;
                    for (size_t vi = 0u; vi < variant_jobs_.size(); ++vi) {
                        const auto& pv = variant_jobs_[vi];
                        const bool g = (pv.dxil_bytes >= kGiantVariantDxilBytes);
                        const bool m = (pv.dxil_bytes >= kMegaVariantDxilBytes);
                        if (!g) {
                            if (can_light &&
                                (best_light_vi == SIZE_MAX ||
                                 pv.pass_priority > best_light_vp ||
                                 (pv.pass_priority == best_light_vp && pv.dxil_bytes < best_light_sz))) {
                                best_light_vi = vi;
                                best_light_vp = pv.pass_priority;
                                best_light_sz = pv.dxil_bytes;
                            }
                        } else if (can_giant) {
                            const bool slot_ok = m
                                ? (mega_variant_active_ < mega_lim && giant_variant_active_ < giant_lim)
                                : (giant_variant_active_ < giant_lim);
                            if (slot_ok) {
                                // Prefer smaller giant DXIL blobs first so progress moves quickly.
                                if (best_giant_vi == SIZE_MAX ||
                                    pv.dxil_bytes < best_giant_sz ||
                                    (pv.dxil_bytes == best_giant_sz && pv.pass_priority > best_giant_vp)) {
                                    best_giant_vi = vi;
                                    best_giant_sz = pv.dxil_bytes;
                                    best_giant_vp = pv.pass_priority;
                                    best_giant_is_mega = m;
                                }
                            }
                        }
                    }
                    size_t picked_vi = SIZE_MAX;
                    bool picked_giant = false;
                    bool picked_mega = false;
                    if (gate_turbo && is_giant_worker && best_giant_vi != SIZE_MAX) {
                        picked_vi = best_giant_vi;
                        picked_giant = true;
                        picked_mega = best_giant_is_mega;
                    } else if (best_light_vi != SIZE_MAX) {
                        picked_vi = best_light_vi;
                        picked_giant = false;
                        picked_mega = false;
                    } else if (best_giant_vi != SIZE_MAX) {
                        picked_vi = best_giant_vi;
                        picked_giant = true;
                        picked_mega = best_giant_is_mega;
                    }
                    if (picked_vi != SIZE_MAX) {
                        const PendingVariantJob pv = variant_jobs_[picked_vi];
                        variant_jobs_.erase(variant_jobs_.begin() + static_cast<std::ptrdiff_t>(picked_vi));
                        vjob.pso_key    = pv.pso_key;
                        vjob.rt_sig     = pv.rt_sig;
                        vjob.is_compute = pv.is_compute;
                        vjob.is_giant   = picked_giant;
                        vjob.is_mega    = picked_mega;
                        vjob.active     = true;
                        if (picked_giant) {
                            ++giant_variant_active_;
                        }
                        if (picked_mega) {
                            ++mega_variant_active_;
                        }
                    }
                }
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

            // 3) Cold DXC pool workers (2..5): active-demand order + strict 1-worker giant lane.
            //    Workers 2..4 NEVER pick mega/giant jobs (>= 4096 B RDNA2 or >= 320 KB HLSL).
            //    Worker 5 is the dedicated mega/giant lane (drains mega/giant first, helps with light if none).
            if (!is_fast_path_worker && !vjob.active && !priority_jobs_.empty()) {
                CompileJob* best = nullptr;
                // v0.12 Fase 3 Bloque 3: when cold DXC is throttled, only cost==0 jobs may be
                // taken by the cold pool (cached DXIL still materializes immediately).
                const bool only_zero = cold_blocked;
                if (worker_idx == kGiantWorkerIdx) {
                    CompileJob* best_cs  = pick_best(priority_jobs_, true, allow_mega, only_zero);
                    CompileJob* best_gfx = pick_best(priority_jobs_, false, allow_mega, only_zero);
                    if (best_gfx && (!best_cs || (job_is_mega(*best_gfx) && !job_is_mega(*best_cs)) ||
                                     (job_is_mega(*best_gfx) == job_is_mega(*best_cs) && rank_job(*best_gfx).tier > rank_job(*best_cs).tier))) {
                        best = best_gfx;
                    } else {
                        best = best_cs;
                    }
                } else if (!prefer_compute) {
                    best = pick_best(priority_jobs_, false, allow_mega, only_zero);
                    if (!best) best = pick_best(priority_jobs_, true, allow_mega, only_zero);
                } else if (worker_idx == 4u || worker_idx == 6u || worker_idx == 8u) {
                    // Dedicated Compute lanes: prioritize active-demand Compute first so CS never starves.
                    best = pick_best(priority_jobs_, true, allow_mega, only_zero);
                    if (!best) best = pick_best(priority_jobs_, false, allow_mega, only_zero);
                } else {
                    CompileJob* best_cs  = pick_best(priority_jobs_, true, allow_mega, only_zero);
                    CompileJob* best_gfx = pick_best(priority_jobs_, false, allow_mega, only_zero);
                    if (best_gfx && (!best_cs || rank_job(*best_gfx).tier > rank_job(*best_cs).tier)) {
                        best = best_gfx;
                    } else {
                        best = best_cs;
                    }
                }
                if (best) {
                    const bool mega = job_is_mega(*best);
                    const bool zero = (job_cost(*best) == 0u);
                    picked_fast_path = zero;
                    picked_cold_dxc = !zero;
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
                const bool only_zero = cold_blocked;
                CompileJob* best = pick_best(jobs_, prefer_compute, allow_mega, only_zero);
                if (!best) best = pick_best(jobs_, !prefer_compute, allow_mega, only_zero);
                if (best) {
                    const bool mega = job_is_mega(*best);
                    const bool zero = (job_cost(*best) == 0u);
                    picked_fast_path = zero;
                    picked_cold_dxc = !zero;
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
                    return stop_workers_ || queue_epoch_ != wait_epoch;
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
                job.is_cold_job = (claimed_stage_count > 0u);
                if (job.is_cold_job) pso_compiling_cold_.fetch_add(1, std::memory_order_relaxed);
                else                 pso_compiling_cached_.fetch_add(1, std::memory_order_relaxed);
            }
        }

        // R13/R2d/R3: materialize a background PSO variant (Graphics, Mesh, or Compute) off the executor thread.
        if (vjob.active) {
            struct ScopedGiantVariantSlot {
                Dx12PipelineManager* pm;
                bool active_giant;
                bool active_mega;
                ~ScopedGiantVariantSlot() {
                    if (!active_giant && !active_mega) return;
                    {
                        std::lock_guard lk(pm->queue_mtx_);
                        if (active_giant && pm->giant_variant_active_ > 0u) --pm->giant_variant_active_;
                        if (active_mega && pm->mega_variant_active_ > 0u) --pm->mega_variant_active_;
                        ++pm->queue_epoch_;
                    }
                    pm->queue_cv_.notify_all();
                }
            } giant_slot_guard{this, vjob.is_giant, vjob.is_mega};

            active_compile_stage_.store(5u, std::memory_order_relaxed);
            active_compile_hash_.store(vjob.pso_key, std::memory_order_relaxed);
            if (vjob.is_compute) {
                std::vector<uint8_t> cs_copy;
                uint64_t cs_hash_copy = 0u;
                bool body_ready = false;
                {
                    std::lock_guard lk(pso_mtx_);
                    auto it = records_.find(vjob.pso_key);
                    if (it != records_.end() && it->second.is_compute && it->second.dxil_ready &&
                        !it->second.compute_pso) {
                        cs_copy = it->second.cs_dxil;
                        cs_hash_copy = it->second.cs_hash;
                        body_ready = !cs_copy.empty();
                    }
                }
                if (!body_ready && cs_hash_copy != 0u) {
                    auto& comp = mendoza::shader::DxilCompiler::instance();
                    if (comp.try_load_cached("cs_6_6", cs_hash_copy, cs_copy) && !cs_copy.empty()) {
                        body_ready = true;
                    }
                }
                if (body_ready) {
                    const uint32_t reloaded_cs_bytes = static_cast<uint32_t>((std::min<size_t>)(cs_copy.size(), UINT32_MAX));
                    const uint64_t cs_lib_id = cs_hash_copy != 0u ? cs_hash_copy : vjob.pso_key;
                    const bool allow_cold_pso = (proc_priv_mb < 15500u) && (avail_phys_mb >= 2048u);
                    ID3D12PipelineState* pso = create_native_compute_pso(
                        cs_copy, make_lib_key_w("CS2", cs_lib_id, 0), allow_cold_pso);
                    cs_copy.clear();
                    cs_copy.shrink_to_fit();
                    if (pso) {
                        std::lock_guard lk(pso_mtx_);
                        auto it = records_.find(vjob.pso_key);
                        if (it != records_.end() && it->second.is_compute) {
                            if (reloaded_cs_bytes > it->second.cached_dxil_bytes) {
                                it->second.cached_dxil_bytes = reloaded_cs_bytes;
                            }
                            if (!it->second.compute_pso) {
                                it->second.compute_pso = pso;
                            } else {
                                pso->Release();
                            }
                            it->second.cs_dxil.clear();
                            it->second.cs_dxil.shrink_to_fit();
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
                variant_compiling_.fetch_sub(1, std::memory_order_relaxed);
                pso_jobs_completed_.fetch_add(1, std::memory_order_relaxed);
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
            uint64_t rec_vs_hash = 0, rec_ms_hash = 0, rec_ps_hash = 0, rec_cs_hash = 0;
            {
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(vjob.pso_key);
                if (it != records_.end() && it->second.dxil_ready) {
                    is_mesh      = it->second.is_mesh;
                    vs_param_cnt = it->second.vs_param_count;
                    rec_vs_hash  = it->second.vs_hash;
                    rec_ms_hash  = it->second.ms_hash;
                    rec_ps_hash  = it->second.ps_hash;
                    rec_cs_hash  = it->second.cs_hash;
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
            if (!body_ready && (rec_vs_hash != 0u || rec_ms_hash != 0u)) {
                auto& comp = mendoza::shader::DxilCompiler::instance();
                if (is_mesh && ms_copy.empty() && rec_ms_hash != 0u) {
                    comp.try_load_cached("ms_6_6", rec_ms_hash, ms_copy);
                } else if (!is_mesh && vs_copy.empty() && rec_vs_hash != 0u) {
                    comp.try_load_cached("vs_6_6", rec_vs_hash, vs_copy);
                }
                if (ps_copy.empty() && rec_ps_hash != 0u) {
                    comp.try_load_cached("ps_6_6", rec_ps_hash, ps_copy);
                }
                body_ready = is_mesh ? !ms_copy.empty() : !vs_copy.empty();
            }
            if (body_ready) {
                const uint32_t reloaded_gfx_bytes = static_cast<uint32_t>((std::min<size_t>)(
                    vs_copy.size() + ms_copy.size() + ps_copy.size(), UINT32_MAX));
                const uint64_t sig_h = vjob.rt_sig.hash();
                const uint64_t ds_key_h = has_ds ? hash_ds_desc(ds_copy) : 0u;
                const bool allow_cold_pso = (proc_priv_mb < 15500u) && (avail_phys_mb >= 2048u);
                ID3D12PipelineState* pso = nullptr;
                if (is_mesh) {
                    pso = create_native_mesh_pso(
                        ms_copy, ps_copy, vjob.rt_sig,
                        make_lib_key_w("M5", vjob.pso_key, sig_h, ds_key_h),
                        has_blend ? &blend_copy : nullptr,
                        has_ds ? &ds_copy : nullptr, vjob.pso_key, allow_cold_pso);
                } else {
                    pso = create_native_graphics_pso(
                        vs_copy, ps_copy, vjob.rt_sig,
                        make_lib_key_w(vjob.rt_sig.is_rectlist ? "G4R2" : "G4", vjob.pso_key, sig_h, ds_key_h), vs_param_cnt,
                        has_blend ? &blend_copy : nullptr,
                        has_ds ? &ds_copy : nullptr, vjob.pso_key, allow_cold_pso);
                }
                vs_copy.clear(); vs_copy.shrink_to_fit();
                ms_copy.clear(); ms_copy.shrink_to_fit();
                ps_copy.clear(); ps_copy.shrink_to_fit();
                if (pso) {
                    bool inserted = false;
                    {
                        std::lock_guard lk(pso_mtx_);
                        auto it = records_.find(vjob.pso_key);
                        if (it != records_.end()) {
                            if (reloaded_gfx_bytes > it->second.cached_dxil_bytes) {
                                it->second.cached_dxil_bytes = reloaded_gfx_bytes;
                            }
                            auto [vit, ins] = it->second.gfx_variants.emplace(sig_h, pso);
                            inserted = ins;
                            if (!inserted) pso->Release();
                            // Bloque 3: Release duplicated DXIL bytecode once a native variant is materialized;
                            // future variants reload from shader_cache/ on demand in <0.1 ms.
                            it->second.vs_dxil.clear(); it->second.vs_dxil.shrink_to_fit();
                            it->second.ms_dxil.clear(); it->second.ms_dxil.shrink_to_fit();
                            it->second.ps_dxil.clear(); it->second.ps_dxil.shrink_to_fit();
                        } else {
                            pso->Release();
                        }
                    }
                    if (inserted) {
                        record_runtime_pso_variant(
                            vjob.pso_key, is_mesh, vjob.rt_sig,
                            has_blend ? &blend_copy : nullptr,
                            has_ds ? &ds_copy : nullptr,
                            rec_vs_hash, rec_ms_hash, rec_ps_hash, rec_cs_hash);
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
            variant_compiling_.fetch_sub(1, std::memory_order_relaxed);
            pso_jobs_completed_.fetch_add(1, std::memory_order_relaxed);
            continue;
        }

        bool compiled_cold = false;
        const bool allow_giant_now = !cold_throttled_now &&
                                     ((worker_idx == kGiantWorkerIdx) || gate_turbo_active_.load(std::memory_order_acquire));
        const bool was_cold_job = job.is_cold_job;
        const CompileOutcome outcome = process_job(job, allow_giant_now, compiled_cold);
        if (was_cold_job) pso_compiling_cold_.fetch_sub(1, std::memory_order_relaxed);
        else              pso_compiling_cached_.fetch_sub(1, std::memory_order_relaxed);
        if (outcome == CompileOutcome::Deferred) {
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
                priority_jobs_.push_back(std::move(job));
                ++queue_epoch_;
            }
            mega_jobs_isolated_.fetch_add(1, std::memory_order_relaxed);
            jobs_deferred_.fetch_add(1, std::memory_order_relaxed);
            queue_cv_.notify_all();
            continue;
        }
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

Dx12PipelineManager::CompileOutcome Dx12PipelineManager::process_job(const CompileJob& job, bool is_giant_worker, bool& out_compiled_cold) {
    out_compiled_cold = false;
    bool deferred_giant = false;

    // R3 Bloque 1.1: persist immutable RDNA2 ISA blobs and PSO manifest off-thread for active/queued PSOs.
    {
        auto& isa_cache = mendoza::shader::IsaCache::instance();
        if (isa_cache.is_initialized()) {
            if (job.vs.hash != 0u && !job.vs.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Vertex, job.vs.hash,
                                             job.vs.rdna2_code.data(), job.vs.rdna2_code.size());
                if (!job.vs.fetch_attrs.empty()) {
                    save_fetch_attrs_sidecar(isa_cache.root_dir(), mendoza::shader::IsaStageKind::Vertex,
                                             job.vs.hash, job.vs.fetch_attrs);
                }
            }
            if (job.ms.hash != 0u && !job.ms.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Mesh, job.ms.hash,
                                             job.ms.rdna2_code.data(), job.ms.rdna2_code.size());
            }
            if (job.ps.hash != 0u && !job.ps.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Pixel, job.ps.hash,
                                             job.ps.rdna2_code.data(), job.ps.rdna2_code.size());
            }
            if (job.cs.hash != 0u && !job.cs.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Compute, job.cs.hash,
                                             job.cs.rdna2_code.data(), job.cs.rdna2_code.size());
            }
            mendoza::shader::IsaPsoManifestEntry me{};
            me.pso_key = job.pso_key;
            me.vs_hash = job.vs.hash;
            me.ms_hash = job.ms.hash;
            me.ps_hash = job.ps.hash;
            me.cs_hash = job.cs.hash;
            if (job.is_compute) me.flags |= mendoza::shader::kIsaPsoFlagCompute;
            if (job.is_mesh)    me.flags |= mendoza::shader::kIsaPsoFlagMesh;
            if (job.has_hint_rt_sig &&
                pso_shared::is_valid_rt_sig_hint(job.hint_rt_sig.num_rtvs, job.hint_rt_sig.topo_type,
                                                 job.hint_rt_sig.rtv_formats, job.hint_rt_sig.dsv_format)) {
                me.flags       |= mendoza::shader::kIsaPsoFlagHasRtSig;
                if (job.hint_rt_sig.is_rectlist != 0) me.flags |= mendoza::shader::kIsaPsoFlagRectlistVs;
                me.num_rtvs     = job.hint_rt_sig.num_rtvs;
                me.topo_type    = job.hint_rt_sig.topo_type;
                me.sample_count = job.hint_rt_sig.sample_count;
                me.is_rectlist  = job.hint_rt_sig.is_rectlist;
                for (uint8_t i = 0; i < 8u; ++i) {
                    me.rtv_formats[i] = static_cast<uint32_t>(job.hint_rt_sig.rtv_formats[i]);
                }
                me.dsv_format   = static_cast<uint32_t>(job.hint_rt_sig.dsv_format);
            }
            if (job.has_blend_desc && sizeof(D3D12_BLEND_DESC) <= sizeof(me.blend_bytes)) {
                me.flags         |= mendoza::shader::kIsaPsoFlagHasBlend;
                me.blend_hash     = hash_blend_desc(job.guest_blend_desc);
                me.blend_bytes_sz = static_cast<uint32_t>(sizeof(D3D12_BLEND_DESC));
                std::memcpy(me.blend_bytes, &job.guest_blend_desc, sizeof(D3D12_BLEND_DESC));
            }
            if (job.has_ds_desc && sizeof(D3D12_DEPTH_STENCIL_DESC) <= sizeof(me.ds_bytes)) {
                me.flags      |= mendoza::shader::kIsaPsoFlagHasDs;
                me.ds_hash     = hash_ds_desc(job.guest_ds_desc);
                me.ds_bytes_sz = static_cast<uint32_t>(sizeof(D3D12_DEPTH_STENCIL_DESC));
                std::memcpy(me.ds_bytes, &job.guest_ds_desc, sizeof(D3D12_DEPTH_STENCIL_DESC));
            }
            isa_cache.persist_pso_entry(me);
        }
    }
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
        info.fetch_attrs = sp.fetch_attrs;
        active_compile_stage_.store(static_cast<uint8_t>(sp.stage_kind), std::memory_order_relaxed);
        active_compile_hash_.store(sp.hash, std::memory_order_relaxed);
        const auto dxc_t0 = std::chrono::steady_clock::now();
        mendoza::shader::TranslatedShader tr{};
        if (!translator.translate_stage_detailed(info, tr, false, false, is_giant_worker) || tr.dxil.empty()) {
            if (tr.giant_busy) {
                if (sk != 0u) {
                    std::lock_guard lk(queue_mtx_);
                    known_giant_stages_.insert(sk);
                }
                deferred_giant = true;
            }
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

    bool used_fallback_dxil = false;
    if (job.is_compute) {
        ok = translate_one(job.cs, ShaderStage::Compute, cs_dxil) && !cs_dxil.empty();
    } else if (job.is_mesh) {
        const bool ms_ok = translate_one(job.ms, ShaderStage::Mesh, ms_dxil);
        const bool ps_ok = translate_one(job.ps, ShaderStage::Pixel, ps_dxil);
        if (ms_dxil.empty()) { ms_dxil = fallback_ms_dxil_; used_fallback_dxil = true; }
        if (ps_dxil.empty() && !job.ps.rdna2_code.empty()) { ps_dxil = fallback_ps_dxil_; used_fallback_dxil = true; }
        ok = (ms_ok || ps_ok) && !ms_dxil.empty();
    } else {
        const bool vs_ok = translate_one(job.vs, ShaderStage::Vertex, vs_dxil);
        const bool ps_ok = translate_one(job.ps, ShaderStage::Pixel, ps_dxil);
        if (vs_dxil.empty()) { vs_dxil = fallback_vs_dxil_; used_fallback_dxil = true; }
        if (ps_dxil.empty() && !job.ps.rdna2_code.empty()) { ps_dxil = fallback_ps_dxil_; used_fallback_dxil = true; }
        ok = (vs_ok || ps_ok) && !vs_dxil.empty();
    }

    if (deferred_giant) {
        return CompileOutcome::Deferred;
    }

    // Pre-materialize native Compute PSO (and Graphics/Mesh PSO when RT signature hint is known)
    // on the background worker so ID3D12PipelineLibrary1 populates and gets high lib_hit rates.
    // R2d: Never fabricate a synthetic RGBA8_UNORM RT signature for Mesh PSOs without a real
    // hint_rt_sig — unused Mesh variants take up to 14s in the driver and contend with Bink2 4K.
    // v0.12 Fase 3 Candado 2: NEVER store fallback DXIL PSOs under a real guest key.
    ID3D12PipelineState* prebuilt_cs  = nullptr;
    ID3D12PipelineState* prebuilt_gfx = nullptr;
    uint64_t prebuilt_sig_h = 0;
    const bool debug_layer_on = Dx12ContextManager::instance().ctx().debug_layer_enabled;
    const bool allow_store_prebuilt = !used_fallback_dxil && !debug_layer_on;
    if (ok && !debug_layer_on && !mendoza::bink::is_bink_video_active()) {
        // R2d: Never run speculative PSO prebuild (not even Load*Pipeline) under D3D12 Debug Layer
        // or for giant >=256 KB DXIL shaders — D3D12SDKLayers validates full DXIL inside
        // LoadComputePipeline while holding lib_mtx_ for >20s. On-demand variant/compute jobs
        // still materialize every PSO actually used by the frame.
        constexpr size_t kMaxSpeculativePrebuildDxilBytes = 262144u;
        uint64_t spec_priv_mb = 0u, spec_rss_mb = 0u, spec_avail_mb = 8192u;
        query_process_memory_mb(spec_priv_mb, spec_rss_mb, spec_avail_mb);
        const bool allow_cold_spec = (spec_priv_mb < 15500u) && (spec_avail_mb >= 2048u);
        if (job.is_compute) {
            if (cs_dxil.size() < kMaxSpeculativePrebuildDxilBytes) {
                const uint64_t cs_lib_id = job.cs.hash != 0u ? job.cs.hash : job.pso_key;
                prebuilt_cs = create_native_compute_pso(
                    cs_dxil, make_lib_key_w("CS2", cs_lib_id, 0), allow_cold_spec, nullptr, allow_store_prebuilt);
            }
        } else if (job.is_mesh) {
            if (job.has_hint_rt_sig &&
                pso_shared::is_valid_rt_sig_hint(job.hint_rt_sig.num_rtvs, job.hint_rt_sig.topo_type,
                                                 job.hint_rt_sig.rtv_formats, job.hint_rt_sig.dsv_format) &&
                (ms_dxil.size() + ps_dxil.size() < kMaxSpeculativePrebuildDxilBytes)) {
                prebuilt_sig_h = job.hint_rt_sig.hash();
                const uint64_t ds_key_h = job.has_ds_desc ? hash_ds_desc(job.guest_ds_desc) : 0u;
                prebuilt_gfx = create_native_mesh_pso(
                    ms_dxil, ps_dxil, job.hint_rt_sig,
                    make_lib_key_w("M5", job.pso_key, prebuilt_sig_h, ds_key_h),
                    job.has_blend_desc ? &job.guest_blend_desc : nullptr,
                    job.has_ds_desc ? &job.guest_ds_desc : nullptr,
                    job.pso_key, allow_cold_spec, nullptr, allow_store_prebuilt);
            }
        } else if (job.has_hint_rt_sig &&
                   pso_shared::is_valid_rt_sig_hint(job.hint_rt_sig.num_rtvs, job.hint_rt_sig.topo_type,
                                                    job.hint_rt_sig.rtv_formats, job.hint_rt_sig.dsv_format) &&
                   (vs_dxil.size() + ps_dxil.size() < kMaxSpeculativePrebuildDxilBytes)) {
            prebuilt_sig_h = job.hint_rt_sig.hash();
            const uint64_t ds_key_h = job.has_ds_desc ? hash_ds_desc(job.guest_ds_desc) : 0u;
            prebuilt_gfx = create_native_graphics_pso(
                vs_dxil, ps_dxil, job.hint_rt_sig,
                make_lib_key_w(job.hint_rt_sig.is_rectlist ? "G4R2" : "G4", job.pso_key, prebuilt_sig_h, ds_key_h),
                vs_param_cnt,
                job.has_blend_desc ? &job.guest_blend_desc : nullptr,
                job.has_ds_desc ? &job.guest_ds_desc : nullptr,
                job.pso_key, allow_cold_spec, nullptr, allow_store_prebuilt);
        }
    }

    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(job.pso_key);
        if (it != records_.end() && it->second.is_compute == job.is_compute) {
            if (ok) {
                const size_t total_dxil_b = vs_dxil.size() + ms_dxil.size() + ps_dxil.size() + cs_dxil.size();
                it->second.cached_dxil_bytes = static_cast<uint32_t>((std::min<size_t>)(total_dxil_b, UINT32_MAX));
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
                    it->second.cs_dxil.clear();
                    it->second.cs_dxil.shrink_to_fit();
                }
                if (prebuilt_gfx) {
                    auto [vit, inserted] = it->second.gfx_variants.emplace(prebuilt_sig_h, prebuilt_gfx);
                    if (inserted) {
                        prebuilt_gfx = nullptr;
                    }
                    it->second.vs_dxil.clear(); it->second.vs_dxil.shrink_to_fit();
                    it->second.ms_dxil.clear(); it->second.ms_dxil.shrink_to_fit();
                    it->second.ps_dxil.clear(); it->second.ps_dxil.shrink_to_fit();
                }
                if (!used_fallback_dxil) {
                    // Release DXIL bytecode unconditionally once persisted in shader_cache/;
                    // compute, graphics, and mesh resolvers/workers reload via try_load_cached().
                    if (it->second.vs_hash != 0u && !it->second.vs_dxil.empty()) {
                        it->second.vs_dxil.clear(); it->second.vs_dxil.shrink_to_fit();
                    }
                    if (it->second.ms_hash != 0u && !it->second.ms_dxil.empty()) {
                        it->second.ms_dxil.clear(); it->second.ms_dxil.shrink_to_fit();
                    }
                    if (it->second.ps_hash != 0u && !it->second.ps_dxil.empty()) {
                        it->second.ps_dxil.clear(); it->second.ps_dxil.shrink_to_fit();
                    }
                    if (it->second.cs_hash != 0u && !it->second.cs_dxil.empty()) {
                        it->second.cs_dxil.clear(); it->second.cs_dxil.shrink_to_fit();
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
    // Bloque 3: Release raw RDNA2 bytecode from raw_stage_code_ once stage DXIL is cached
    // and no longer queued in pending_isa_persist_.
    if (ok) {
        const uint64_t stage_pairs[4][2] = {
            { 1u, job.vs.hash }, { 2u, job.ps.hash }, { 3u, job.cs.hash }, { 4u, job.ms.hash }
        };
        uint64_t done_candidates[4]{};
        size_t done_n = 0u;
        {
            std::lock_guard lk(queue_mtx_);
            for (const auto& sp : stage_pairs) {
                if (sp[1] == 0u) continue;
                if (completed_stage_hashes_.find(stage_cache_key(static_cast<uint32_t>(sp[0]), sp[1])) != completed_stage_hashes_.end()) {
                    done_candidates[done_n++] = sp[1];
                }
            }
        }
        uint64_t to_evict[4]{};
        size_t evict_n = 0u;
        if (done_n > 0u) {
            std::lock_guard ilk(isa_persist_mtx_);
            for (size_t i = 0; i < done_n; ++i) {
                bool in_persist = false;
                for (const auto& pit : pending_isa_persist_) {
                    if (pit.hash == done_candidates[i]) { in_persist = true; break; }
                }
                if (!in_persist) {
                    to_evict[evict_n++] = done_candidates[i];
                }
            }
        }
        if (evict_n > 0u) {
            std::lock_guard lk(pso_mtx_);
            for (size_t i = 0; i < evict_n; ++i) {
                raw_stage_code_.erase(to_evict[i]);
            }
        }
    }
    if (prebuilt_cs)  prebuilt_cs->Release();
    if (prebuilt_gfx) prebuilt_gfx->Release();
    pso_compiling_.fetch_sub(1, std::memory_order_relaxed);
    pso_jobs_completed_.fetch_add(1, std::memory_order_relaxed);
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
    auto make_suffix = [](const char* prof) {
        char buf[24]{};
        std::snprintf(buf, sizeof(buf), "_%08x.dxil",
                      mendoza::shader::current_lifter_abi_hash_for_profile(prof));
        return std::string(buf);
    };
    const std::string suf_vs = make_suffix("vs_6_6");
    const std::string suf_ps = make_suffix("ps_6_6");
    const std::string suf_cs = make_suffix("cs_6_6");
    const std::string suf_ms = make_suffix("ms_6_6");
    const size_t suf_len = suf_vs.size();

    std::vector<std::filesystem::path> dirs;
    if (const char* env_sc = std::getenv("MENDOZA_SHADER_CACHE_DIR"); env_sc && *env_sc) {
        dirs.push_back(std::filesystem::path(env_sc));
    }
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
                if (fname.size() < suf_len + 17u) continue;
                const size_t hash_pos = fname.size() - suf_len - 16u;
                if (hash_pos == 0u || fname[hash_pos - 1u] != '_') continue;
                const uint32_t st_kind = parse_stage_kind_from_prefix(fname, hash_pos - 1u);
                if (st_kind == 0u) continue;
                const std::string& want_suf = (st_kind == 1u) ? suf_vs
                                            : (st_kind == 2u) ? suf_ps
                                            : (st_kind == 3u) ? suf_cs : suf_ms;
                if (fname.compare(fname.size() - suf_len, suf_len, want_suf) != 0) continue;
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
    spdlog::info("[Dx12Pipeline] Seeded {} cached DXIL stages from disk (abi=0x{:08X}, vs/ps=0x{:08X}, ms=0x{:08X}, cs=0x{:08X})",
                 seeded,
                 mendoza::shader::current_lifter_abi_hash(),
                 mendoza::shader::current_lifter_abi_hash_for_profile("vs_6_6"),
                 mendoza::shader::current_lifter_abi_hash_for_profile("ms_6_6"),
                 mendoza::shader::current_lifter_abi_hash_for_profile("cs_6_6"));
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
    uint32_t dxil_bytes = 0u;
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || !it->second.dxil_ready) return;
        if (it->second.gfx_variants.find(sig_h) != it->second.gfx_variants.end()) return;
        if (it->second.variant_inflight.find(sig_h) != it->second.variant_inflight.end()) return;
        const size_t live_b = it->second.vs_dxil.size() + it->second.ms_dxil.size() + it->second.ps_dxil.size();
        const size_t total_b = (std::max<size_t>)(live_b, static_cast<size_t>(it->second.cached_dxil_bytes));
        dxil_bytes = static_cast<uint32_t>((std::min<size_t>)(total_b, UINT32_MAX));
        it->second.variant_inflight.emplace(sig_h, 1u);
    }
    bool had_dropped = false;
    PendingVariantJob dropped{};
    {
        std::lock_guard lk(queue_mtx_);
        if (variant_jobs_.size() >= 2048u) {
            dropped = variant_jobs_.back();
            had_dropped = true;
            variant_jobs_.pop_back();
        }
        PendingVariantJob pv{};
        pv.pso_key       = pso_key;
        pv.rt_sig        = rt_sig;
        pv.dxil_bytes    = dxil_bytes;
        pv.pass_priority = rt_sig_pass_priority(rt_sig);
        pv.is_compute    = false;
        if (pv.pass_priority >= 4u) {
            variant_jobs_.push_front(pv);
        } else {
            variant_jobs_.push_back(pv);
        }
        ++queue_epoch_;
        if (!had_dropped) {
            variant_compiling_.fetch_add(1, std::memory_order_relaxed);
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
    uint32_t dxil_bytes = 0u;
    {
        std::lock_guard lk(pso_mtx_);
        auto it = records_.find(pso_key);
        if (it == records_.end() || !it->second.is_compute || !it->second.dxil_ready) return;
        if (it->second.compute_pso || it->second.compute_pso_inflight) return;
        const size_t total_b = (std::max<size_t>)(it->second.cs_dxil.size(), static_cast<size_t>(it->second.cached_dxil_bytes));
        dxil_bytes = static_cast<uint32_t>((std::min<size_t>)(total_b, UINT32_MAX));
        it->second.compute_pso_inflight = true;
    }
    bool had_dropped = false;
    PendingVariantJob dropped{};
    {
        std::lock_guard lk(queue_mtx_);
        if (variant_jobs_.size() >= 2048u) {
            dropped = variant_jobs_.back();
            had_dropped = true;
            variant_jobs_.pop_back();
        }
        PendingVariantJob pv{};
        pv.pso_key       = pso_key;
        pv.dxil_bytes    = dxil_bytes;
        pv.pass_priority = 5u;
        pv.is_compute    = true;
        variant_jobs_.push_front(pv);
        ++queue_epoch_;
        if (!had_dropped) {
            variant_compiling_.fetch_add(1, std::memory_order_relaxed);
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
                if (kind == 1u) {
                    auto fit = raw_stage_fetch_attrs_.find(h);
                    if (fit != raw_stage_fetch_attrs_.end()) {
                        dst.fetch_attrs = fit->second;
                    }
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
            std::lock_guard ilk(isa_persist_mtx_);
            if (job.vs.hash != 0u && !job.vs.rdna2_code.empty()) queue_stage_isa_persist_locked(1u, job.vs.hash);
            if (job.ms.hash != 0u && !job.ms.rdna2_code.empty()) queue_stage_isa_persist_locked(4u, job.ms.hash);
            if (job.ps.hash != 0u && !job.ps.rdna2_code.empty()) queue_stage_isa_persist_locked(2u, job.ps.hash);
            if (job.cs.hash != 0u && !job.cs.rdna2_code.empty()) queue_stage_isa_persist_locked(3u, job.cs.hash);
        }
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
                    if (!ready && it->second.vs_hash != 0u) {
                        const uint64_t vh = it->second.vs_hash;
                        const uint64_t ph = it->second.ps_hash;
                        // Reload on demand from disk cache without holding pso_mtx_
                        (void)vh; (void)ph;
                        ready = true;
                    }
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
        // Never run LoadGraphicsPipeline synchronously on the executor thread outside Bink2:
        // driver shader-cache misses (e.g. after ABI rotation or under Debug Layer) can invoke
        // nvgpucomp64 for >1-30s and trip RAGE's 30s render-thread watchdog. Offload before
        // disk DXIL reload so Fast-Path workers (#0..#1) materialize it asynchronously.
        if (Dx12ContextManager::instance().ctx().debug_layer_enabled ||
            !mendoza::bink::is_bink_video_active() ||
            bink_intro_finished_.load(std::memory_order_acquire)) {
            enqueue_variant_on_demand(pso_key, rt_sig);
            fallback_uses_.fetch_add(1, std::memory_order_relaxed);
            if (out_is_fallback) *out_is_fallback = true;
            return get_or_create_fallback_graphics_pso(rt_sig);
        }
        if (vs_copy.empty()) {
            uint64_t vh = 0u, ph = 0u;
            {
                std::lock_guard lk(pso_mtx_);
                if (auto it = records_.find(pso_key); it != records_.end()) {
                    vh = it->second.vs_hash;
                    ph = it->second.ps_hash;
                }
            }
            auto& comp = mendoza::shader::DxilCompiler::instance();
            if (vh != 0u) comp.try_load_cached("vs_6_6", vh, vs_copy);
            if (ph != 0u && ps_copy.empty()) comp.try_load_cached("ps_6_6", ph, ps_copy);
            if (vs_copy.empty()) {
                fallback_uses_.fetch_add(1, std::memory_order_relaxed);
                if (out_is_fallback) *out_is_fallback = true;
                return get_or_create_fallback_graphics_pso(rt_sig);
            }
        }
        const uint64_t ds_key_h = has_ds ? hash_ds_desc(ds_copy) : 0u;
        ID3D12PipelineState* pso = create_native_graphics_pso(
            vs_copy, ps_copy, rt_sig,
            make_lib_key_w(rt_sig.is_rectlist ? "G4R2" : "G4", pso_key, sig_h, ds_key_h), vs_param_cnt,
            has_blend ? &blend_copy : nullptr,
            has_ds ? &ds_copy : nullptr,
            pso_key,
            /*allow_cold_compile=*/false,
            nullptr);
        if (pso) {
            bool inserted = false;
            uint64_t r_vs = 0, r_ps = 0;
            {
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(pso_key);
                if (it != records_.end()) {
                    r_vs = it->second.vs_hash;
                    r_ps = it->second.ps_hash;
                    auto [vit, ins] = it->second.gfx_variants.emplace(sig_h, pso);
                    inserted = ins;
                    if (!inserted) {
                        pso->Release();
                        pso = vit->second;
                    }
                    if (out_is_fallback) *out_is_fallback = false;
                } else {
                    pso->Release();
                    pso = nullptr;
                }
            }
            if (pso) {
                if (inserted) {
                    record_runtime_pso_variant(
                        pso_key, false, rt_sig,
                        has_blend ? &blend_copy : nullptr,
                        has_ds ? &ds_copy : nullptr,
                        r_vs, 0, r_ps, 0);
                }
                return pso;
            }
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
            // Refuse to bind/fallback as Mesh PSO and report once.
            static std::atomic<uint32_t> s_dispatch_mesh_on_cs_logs{0};
            if (s_dispatch_mesh_on_cs_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
                spdlog::warn("[Dx12Pipeline] DispatchMesh on compute PSO pso=0x{:016X} "
                             "cs_hash=0x{:016X} ms_hash=0x{:016X} (no Mesh stage registered)",
                             pso_key, it->second.cs_hash, it->second.ms_hash);
            }
            if (out_is_fallback) *out_is_fallback = false;
            return nullptr;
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
                    if (!ready && it->second.ms_hash != 0u) {
                        ready = true;
                    }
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
        // Never run LoadPipeline(Mesh) synchronously on the executor thread outside Bink2:
        // heavy -O3 Mesh+Pixel PSOs can spend >30s inside nvgpucomp64 on first driver load
        // and trigger RAGE's 30s watchdog. Offload to Fast-Path workers before disk reload.
        if (Dx12ContextManager::instance().ctx().debug_layer_enabled ||
            !mendoza::bink::is_bink_video_active() ||
            bink_intro_finished_.load(std::memory_order_acquire)) {
            enqueue_variant_on_demand(pso_key, rt_sig);
            fallback_uses_.fetch_add(1, std::memory_order_relaxed);
            if (out_is_fallback) *out_is_fallback = true;
            return get_or_create_fallback_mesh_pso(rt_sig);
        }
        if (ms_copy.empty()) {
            uint64_t mh = 0u, ph = 0u;
            {
                std::lock_guard lk(pso_mtx_);
                if (auto it = records_.find(pso_key); it != records_.end()) {
                    mh = it->second.ms_hash;
                    ph = it->second.ps_hash;
                }
            }
            auto& comp = mendoza::shader::DxilCompiler::instance();
            if (mh != 0u) comp.try_load_cached("ms_6_6", mh, ms_copy);
            if (ph != 0u && ps_copy.empty()) comp.try_load_cached("ps_6_6", ph, ps_copy);
            if (ms_copy.empty()) {
                fallback_uses_.fetch_add(1, std::memory_order_relaxed);
                if (out_is_fallback) *out_is_fallback = true;
                return get_or_create_fallback_mesh_pso(rt_sig);
            }
        }
        const uint64_t ds_key_h = has_ds ? hash_ds_desc(ds_copy) : 0u;
        ID3D12PipelineState* pso = create_native_mesh_pso(
            ms_copy, ps_copy, rt_sig, make_lib_key_w("M5", pso_key, sig_h, ds_key_h),
            has_blend ? &blend_copy : nullptr,
            has_ds ? &ds_copy : nullptr,
            pso_key,
            /*allow_cold_compile=*/false,
            nullptr);
        if (pso) {
            bool inserted = false;
            uint64_t r_ms = 0, r_ps = 0;
            {
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(pso_key);
                if (it != records_.end()) {
                    r_ms = it->second.ms_hash;
                    r_ps = it->second.ps_hash;
                    auto [vit, ins] = it->second.gfx_variants.emplace(sig_h, pso);
                    inserted = ins;
                    if (!inserted) {
                        pso->Release();
                        pso = vit->second;
                    }
                    if (out_is_fallback) *out_is_fallback = false;
                } else {
                    pso->Release();
                    pso = nullptr;
                }
            }
            if (pso) {
                if (inserted) {
                    record_runtime_pso_variant(
                        pso_key, true, rt_sig,
                        has_blend ? &blend_copy : nullptr,
                        has_ds ? &ds_copy : nullptr,
                        0, r_ms, r_ps, 0);
                }
                return pso;
            }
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
    uint64_t promoted_cs_hash = 0;
    uint64_t promoted_vs_hash = 0;
    std::vector<uint8_t> promoted_raw;

    uint64_t missing_vs_hash = 0u;
    uint64_t reload_cs_hash = 0u;
    bool need_cs_dxil_reload = false;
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
                        promoted_cs_hash = new_cs_hash;
                        promoted_vs_hash = old_vs_hash;
                        promoted_raw     = raw;
                        it->second.is_compute       = true;
                        it->second.cs_hash          = new_cs_hash;
                        it->second.cs_bytes         = static_cast<uint32_t>(raw.size());
                        it->second.dxil_ready       = false;
                        it->second.dxil_failed      = false;
                        it->second.enqueued         = false;
                        it->second.priority_boosted = false;
                        it->second.compute_pso_inflight = false;
                        it->second.cached_dxil_bytes = 0;
                        it->second.cs_dxil.clear();
                        const uint64_t n_prom = promoted_compute_psos_.fetch_add(1, std::memory_order_relaxed) + 1u;
                        if (n_prom <= 32u) {
                            spdlog::info("[Dx12Pipeline] Promoted single-stage VS PSO 0x{:016X} -> Compute (vs=0x{:016X} -> cs=0x{:016X}, {}B)",
                                         pso_key, old_vs_hash, new_cs_hash, raw.size());
                        }
                    }
                } else {
                    missing_vs_hash = it->second.vs_hash;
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
                        reload_cs_hash = it->second.cs_hash;
                        ready = !cs_copy.empty();
                        if (!ready && reload_cs_hash != 0u) {
                            need_cs_dxil_reload = true;
                        }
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
    if (missing_vs_hash != 0u) {
        auto& isa_cache = mendoza::shader::IsaCache::instance();
        std::vector<uint8_t> loaded_raw;
        bool loaded_ok = false;
        if (isa_cache.is_initialized()) {
            char fname[64];
            std::snprintf(fname, sizeof(fname), "isa_%s_%016llx.bin",
                          mendoza::shader::isa_stage_prefix(mendoza::shader::IsaStageKind::Vertex),
                          static_cast<unsigned long long>(missing_vs_hash));
            loaded_ok = mendoza::shader::IsaCache::load_stage_blob(isa_cache.root_dir() / fname, loaded_raw) &&
                        !loaded_raw.empty();
        }
        uint64_t new_cs_hash = 0u;
        if (loaded_ok) {
            XboxShaderStageInfo si{};
            si.stage          = ShaderStage::Compute;
            si.code_ptr       = loaded_raw.data();
            si.code_size      = loaded_raw.size();
            si.prologue_bytes = detect_xbox_shader_prologue(loaded_raw.data(), loaded_raw.size());
            new_cs_hash = compute_rdna2_shader_hash(si);
        }
        if (loaded_ok && new_cs_hash != 0u) {
            bool did_promote = false;
            {
                std::lock_guard lk(pso_mtx_);
                auto it = records_.find(pso_key);
                if (it != records_.end() &&
                    !it->second.is_compute &&
                    it->second.cs_hash == 0u &&
                    it->second.ms_hash == 0u &&
                    it->second.ps_hash == 0u &&
                    it->second.vs_hash == missing_vs_hash) {
                    raw_stage_code_.try_emplace(new_cs_hash, loaded_raw);
                    it->second.is_compute           = true;
                    it->second.cs_hash              = new_cs_hash;
                    it->second.cs_bytes             = static_cast<uint32_t>(loaded_raw.size());
                    it->second.dxil_ready           = false;
                    it->second.dxil_failed          = false;
                    it->second.enqueued             = false;
                    it->second.priority_boosted     = false;
                    it->second.compute_pso_inflight = false;
                    it->second.cached_dxil_bytes = 0;
                    it->second.cs_dxil.clear();
                    it->second.cs_dxil.shrink_to_fit();
                    did_promote = true;
                }
            }
            if (did_promote) {
                promoted_cs_hash = new_cs_hash;
                promoted_vs_hash = missing_vs_hash;
                const uint64_t n_prom = promoted_compute_psos_.fetch_add(1, std::memory_order_relaxed) + 1u;
                if (n_prom <= 32u) {
                    spdlog::info("[Dx12Pipeline] Promoted single-stage VS PSO 0x{:016X} -> Compute via IsaCache (vs=0x{:016X} -> cs=0x{:016X}, {}B)",
                                 pso_key, missing_vs_hash, new_cs_hash, loaded_raw.size());
                }
                promoted_raw   = std::move(loaded_raw);
                need_on_demand = true;
            }
        }
    }
    if (promoted_cs_hash != 0u && !promoted_raw.empty()) {
        auto& isa_cache = mendoza::shader::IsaCache::instance();
        if (isa_cache.is_initialized()) {
            isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Compute, promoted_cs_hash,
                                         promoted_raw.data(), promoted_raw.size());
            mendoza::shader::IsaPsoManifestEntry me{};
            me.pso_key = pso_key;
            me.vs_hash = promoted_vs_hash;
            me.cs_hash = promoted_cs_hash;
            me.flags   = mendoza::shader::kIsaPsoFlagCompute | mendoza::shader::kIsaPsoFlagPromotedVsToCs;
            isa_cache.persist_pso_entry(me);
        }
    }
    if (need_on_demand) {
        enqueue_record_on_demand(pso_key, nullptr);
    } else if (need_boost) {
        note_pso_demand(pso_key, 1u);
    }
    if ((ready || (need_cs_dxil_reload && reload_cs_hash != 0u)) &&
        (Dx12ContextManager::instance().ctx().debug_layer_enabled ||
         !mendoza::bink::is_bink_video_active() ||
         bink_intro_finished_.load(std::memory_order_acquire))) {
        enqueue_compute_pso_on_demand(pso_key);
        fallback_uses_.fetch_add(1, std::memory_order_relaxed);
        if (out_is_fallback) *out_is_fallback = true;
        return get_or_create_fallback_compute_pso();
    }
    if (need_cs_dxil_reload && reload_cs_hash != 0u) {
        auto& comp = mendoza::shader::DxilCompiler::instance();
        if (comp.try_load_cached("cs_6_6", reload_cs_hash, cs_copy) && !cs_copy.empty()) {
            ready = true;
        }
    }

    if (ready) {
        uint64_t cs_lib_id = pso_key;
        {
            std::lock_guard lk(pso_mtx_);
            auto it = records_.find(pso_key);
            if (it != records_.end() && it->second.cs_hash != 0u) {
                cs_lib_id = it->second.cs_hash;
            }
        }
        ID3D12PipelineState* pso = create_native_compute_pso(
            cs_copy, make_lib_key_w("CS2", cs_lib_id, 0), /*allow_cold_compile=*/false, nullptr);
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
                it->second.cs_dxil.clear();
                it->second.cs_dxil.shrink_to_fit();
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
    s.library_misses   = library_misses_.load(std::memory_order_relaxed);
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

PrecompileProgressSnapshot Dx12PipelineManager::precompile_progress() const {
    PrecompileProgressSnapshot snap{};
    uint64_t queued_cold = 0;
    uint64_t queued_cached = 0;
    {
        std::lock_guard lk(queue_mtx_);
        auto count_queue = [&](const std::deque<CompileJob>& q) {
            for (const auto& j : q) {
                const size_t cost =
                    pending_stage_cost(1u, j.vs.hash, j.vs.rdna2_code.size(), completed_stage_hashes_) +
                    pending_stage_cost(4u, j.ms.hash, j.ms.rdna2_code.size(), completed_stage_hashes_) +
                    pending_stage_cost(2u, j.ps.hash, j.ps.rdna2_code.size(), completed_stage_hashes_) +
                    pending_stage_cost(3u, j.cs.hash, j.cs.rdna2_code.size(), completed_stage_hashes_);
                if (cost > 0u) ++queued_cold;
                else           ++queued_cached;
            }
        };
        count_queue(priority_jobs_);
        count_queue(jobs_);
    }
    const uint64_t inflight_cold   = pso_compiling_cold_.load(std::memory_order_relaxed);
    const uint64_t inflight_cached = pso_compiling_cached_.load(std::memory_order_relaxed);
    const uint64_t pv   = variant_compiling_.load(std::memory_order_relaxed);
    const uint64_t done = pso_jobs_completed_.load(std::memory_order_relaxed);
    snap.pending_dxil_jobs    = queued_cold + inflight_cold;
    snap.pending_cache_jobs   = queued_cached + inflight_cached;
    snap.pending_variant_jobs = pv;
    snap.pending_total        = snap.pending_dxil_jobs + snap.pending_cache_jobs + pv;
    snap.completed_jobs       = done;
    snap.total_jobs           = done + snap.pending_total;
    snap.pso_registered       = pso_registered_.load(std::memory_order_relaxed);
    snap.fallback_uses        = fallback_uses_.load(std::memory_order_relaxed);
    snap.active_hash          = active_compile_hash_.load(std::memory_order_relaxed);
    snap.active_stage         = active_compile_stage_.load(std::memory_order_relaxed);
    snap.isa_persisted_blobs  = mendoza::shader::IsaCache::instance().persisted_blobs_count();
    snap.inflight_cold_jobs   = inflight_cold;
    snap.cold_dxc_throttled   = (queued_cold > 0u) && cold_dxc_throttled_.load(std::memory_order_relaxed);
    return snap;
}

uint64_t Dx12PipelineManager::wake_workers_for_gate() {
    // Persist all currently queued active jobs to IsaCache immediately (deduped in O(1))
    // so even if a cold compile is long, every discovered 3D shader is already on disk
    // for offline mendoza_shader_precompile.exe.
    auto& isa_cache = mendoza::shader::IsaCache::instance();
    if (isa_cache.is_initialized()) {
        std::vector<CompileJob> snap_jobs;
        {
            std::lock_guard lk(queue_mtx_);
            snap_jobs.reserve(priority_jobs_.size() + jobs_.size());
            for (const auto& j : priority_jobs_) snap_jobs.push_back(j);
            for (const auto& j : jobs_)          snap_jobs.push_back(j);
        }
        for (const auto& job : snap_jobs) {
            if (job.vs.hash != 0u && !job.vs.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Vertex, job.vs.hash,
                                             job.vs.rdna2_code.data(), job.vs.rdna2_code.size());
                if (!job.vs.fetch_attrs.empty()) {
                    save_fetch_attrs_sidecar(isa_cache.root_dir(), mendoza::shader::IsaStageKind::Vertex,
                                             job.vs.hash, job.vs.fetch_attrs);
                }
            }
            if (job.ms.hash != 0u && !job.ms.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Mesh, job.ms.hash,
                                             job.ms.rdna2_code.data(), job.ms.rdna2_code.size());
            }
            if (job.ps.hash != 0u && !job.ps.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Pixel, job.ps.hash,
                                             job.ps.rdna2_code.data(), job.ps.rdna2_code.size());
            }
            if (job.cs.hash != 0u && !job.cs.rdna2_code.empty()) {
                isa_cache.persist_stage_blob(mendoza::shader::IsaStageKind::Compute, job.cs.hash,
                                             job.cs.rdna2_code.data(), job.cs.rdna2_code.size());
            }
            mendoza::shader::IsaPsoManifestEntry me{};
            me.pso_key = job.pso_key;
            me.vs_hash = job.vs.hash;
            me.ms_hash = job.ms.hash;
            me.ps_hash = job.ps.hash;
            me.cs_hash = job.cs.hash;
            if (job.is_compute) me.flags |= mendoza::shader::kIsaPsoFlagCompute;
            if (job.is_mesh)    me.flags |= mendoza::shader::kIsaPsoFlagMesh;
            if (job.has_hint_rt_sig) {
                me.flags       |= mendoza::shader::kIsaPsoFlagHasRtSig;
                if (job.hint_rt_sig.is_rectlist != 0) me.flags |= mendoza::shader::kIsaPsoFlagRectlistVs;
                me.num_rtvs     = job.hint_rt_sig.num_rtvs;
                me.topo_type    = job.hint_rt_sig.topo_type;
                me.sample_count = job.hint_rt_sig.sample_count;
                me.is_rectlist  = job.hint_rt_sig.is_rectlist;
                for (uint8_t i = 0; i < 8u; ++i) {
                    me.rtv_formats[i] = static_cast<uint32_t>(job.hint_rt_sig.rtv_formats[i]);
                }
                me.dsv_format   = static_cast<uint32_t>(job.hint_rt_sig.dsv_format);
            }
            if (job.has_blend_desc && sizeof(D3D12_BLEND_DESC) <= sizeof(me.blend_bytes)) {
                me.flags         |= mendoza::shader::kIsaPsoFlagHasBlend;
                me.blend_hash     = hash_blend_desc(job.guest_blend_desc);
                me.blend_bytes_sz = static_cast<uint32_t>(sizeof(D3D12_BLEND_DESC));
                std::memcpy(me.blend_bytes, &job.guest_blend_desc, sizeof(D3D12_BLEND_DESC));
            }
            if (job.has_ds_desc && sizeof(D3D12_DEPTH_STENCIL_DESC) <= sizeof(me.ds_bytes)) {
                me.flags      |= mendoza::shader::kIsaPsoFlagHasDs;
                me.ds_hash     = hash_ds_desc(job.guest_ds_desc);
                me.ds_bytes_sz = static_cast<uint32_t>(sizeof(D3D12_DEPTH_STENCIL_DESC));
                std::memcpy(me.ds_bytes, &job.guest_ds_desc, sizeof(D3D12_DEPTH_STENCIL_DESC));
            }
            isa_cache.persist_pso_entry(me);
        }
    }
    queue_cv_.notify_all();
    return pso_compiling_.load(std::memory_order_relaxed) +
           variant_compiling_.load(std::memory_order_relaxed);
}

void Dx12PipelineManager::load_manifest_hints_from_disk() {
    auto& isa_cache = mendoza::shader::IsaCache::instance();
    if (!isa_cache.is_initialized()) return;
    const auto entries = mendoza::shader::IsaCache::load_manifest(isa_cache.root_dir());
    const auto saved_variants = pso_shared::load_runtime_pso_variants(runtime_variants_path_);
    if (!saved_variants.empty()) {
        std::lock_guard vlk(runtime_variants_mtx_);
        for (const auto& rv : saved_variants) {
            const uint64_t dk = pso_shared::runtime_variant_dedup_key(rv);
            if (runtime_variant_keys_.insert(dk).second) {
                runtime_variants_.push_back(rv);
            }
        }
    }
    if (entries.empty() && saved_variants.empty()) return;

    std::lock_guard lk(pso_mtx_);
    size_t with_rt = 0;
    size_t skipped_corrupt = 0;
    size_t with_prom_cs = 0;
    for (const auto& e : entries) {
        if (e.pso_key == 0u) continue;
        manifest_pso_keys_.insert(e.pso_key);
        if ((e.flags & mendoza::shader::kIsaPsoFlagPromotedVsToCs) != 0u && e.cs_hash != 0u) {
            if (manifest_promoted_cs_.try_emplace(e.pso_key, e.cs_hash).second) {
                ++with_prom_cs;
            }
            if (e.vs_hash != 0u) {
                manifest_promoted_vs_to_cs_.try_emplace(e.vs_hash, e.cs_hash);
            }
        }
        if ((e.flags & mendoza::shader::kIsaPsoFlagHasRtSig) != 0u) {
            if (pso_shared::is_manifest_entry_rt_corrupt(
                    e.num_rtvs, e.topo_type, e.rtv_formats, e.dsv_format, e.ps_hash)) {
                ++skipped_corrupt;
                continue;
            }
            GraphicsRtSignature sig{};
            sig.num_rtvs     = (std::min<uint8_t>)(e.num_rtvs, 8u);
            sig.topo_type    = e.topo_type;
            sig.sample_count = e.sample_count > 0u ? e.sample_count : 1u;
            sig.is_rectlist  = e.is_rectlist;
            for (uint8_t i = 0u; i < 8u; ++i) {
                sig.rtv_formats[i] = static_cast<DXGI_FORMAT>(e.rtv_formats[i]);
            }
            sig.dsv_format = static_cast<DXGI_FORMAT>(e.dsv_format);
            manifest_rt_hints_[e.pso_key] = sig;
            ++with_rt;
        }
    }
    for (const auto& rv : saved_variants) {
        if (rv.pso_key == 0u) continue;
        if (manifest_rt_hints_.find(rv.pso_key) != manifest_rt_hints_.end()) continue;
        if (pso_shared::is_manifest_entry_rt_corrupt(
                rv.num_rtvs, rv.topo_type, rv.rtv_formats, rv.dsv_format, 1u)) {
            continue;
        }
        GraphicsRtSignature sig{};
        sig.num_rtvs     = (std::min<uint8_t>)(rv.num_rtvs, 8u);
        sig.topo_type    = rv.topo_type;
        sig.sample_count = rv.sample_count > 0u ? rv.sample_count : 1u;
        sig.is_rectlist  = rv.is_rectlist;
        for (uint8_t i = 0u; i < 8u; ++i) {
            sig.rtv_formats[i] = static_cast<DXGI_FORMAT>(rv.rtv_formats[i]);
        }
        sig.dsv_format = static_cast<DXGI_FORMAT>(rv.dsv_format);
        manifest_rt_hints_[rv.pso_key] = sig;
        ++with_rt;
    }
    spdlog::info("[Dx12Pipeline] Loaded {} PSO manifest keys ({} with RT hints, {} corrupt skipped, {} saved runtime variants, {} promoted VS->CS) for proactive post-Bink2 prewarm",
                 manifest_pso_keys_.size(), with_rt, skipped_corrupt, saved_variants.size(), with_prom_cs);
}

void Dx12PipelineManager::queue_stage_isa_persist_locked(uint32_t stage_kind, uint64_t hash) {
    if (stage_kind == 0u || hash == 0u) return;
    const uint64_t key = stage_cache_key(stage_kind, hash);
    if (!isa_persist_queued_.insert(key).second) return;
    if (pending_isa_persist_.size() >= 16384u) return;
    pending_isa_persist_.push_back(IsaPersistItem{stage_kind, hash});
}

void Dx12PipelineManager::drain_isa_persist_batch(size_t max_items) {
    auto& isa_cache = mendoza::shader::IsaCache::instance();
    if (!isa_cache.is_initialized() || max_items == 0u) return;

    std::vector<IsaPersistItem> batch;
    {
        std::lock_guard ilk(isa_persist_mtx_);
        if (pending_isa_persist_.empty()) return;
        const size_t n = (std::min)(max_items, pending_isa_persist_.size());
        batch.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            batch.push_back(pending_isa_persist_.front());
            pending_isa_persist_.pop_front();
        }
    }

    for (const auto& item : batch) {
        std::vector<uint8_t> code;
        std::vector<Rdna2FetchAttr> fattrs;
        {
            std::lock_guard lk(pso_mtx_);
            auto cit = raw_stage_code_.find(item.hash);
            if (cit != raw_stage_code_.end()) {
                code = cit->second;
            }
            if (item.stage_kind == 1u) {
                auto fit = raw_stage_fetch_attrs_.find(item.hash);
                if (fit != raw_stage_fetch_attrs_.end()) {
                    fattrs = fit->second;
                }
            }
        }
        if (code.empty()) continue;
        mendoza::shader::IsaStageKind kind = mendoza::shader::IsaStageKind::Vertex;
        switch (item.stage_kind) {
            case 1u: kind = mendoza::shader::IsaStageKind::Vertex;  break;
            case 2u: kind = mendoza::shader::IsaStageKind::Pixel;   break;
            case 3u: kind = mendoza::shader::IsaStageKind::Compute; break;
            case 4u: kind = mendoza::shader::IsaStageKind::Mesh;    break;
            default: continue;
        }
        isa_cache.persist_stage_blob(kind, item.hash, code.data(), code.size());
        if (item.stage_kind == 1u && !fattrs.empty()) {
            save_fetch_attrs_sidecar(isa_cache.root_dir(), kind, item.hash, fattrs);
        }
    }
}

uint64_t Dx12PipelineManager::trigger_proactive_prewarm_from_manifest() {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    // R2d/R3b: Never run speculative post-Bink2 variant prewarm under D3D12 Debug Layer;
    // D3D12SDKLayers stalls lib_mtx_ for >10s on 140+ CS variants and starves UI PSOs.
    if (Dx12ContextManager::instance().ctx().debug_layer_enabled) return 0u;
    {
        uint64_t priv_mb = 0u, rss_mb = 0u, avail_mb = 0u;
        query_process_memory_mb(priv_mb, rss_mb, avail_mb);
        if (priv_mb > 12500u) {
            spdlog::info("[Dx12Pipeline] Skipping speculative post-Bink2 prewarm (PrivateUsage={} MB > 12500 MB)",
                         priv_mb);
            return 0u;
        }
    }

    // Snapshot completed stage hashes so we can also proactively prewarm registered PSOs
    // whose DXIL stages are already on disk (zero cold DXC cost during Onboarding/menus).
    std::unordered_set<uint64_t> completed_snap;
    {
        std::lock_guard lk(queue_mtx_);
        completed_snap = completed_stage_hashes_;
    }

    std::vector<CompileJob> to_push;
    std::vector<uint64_t>   keys_marked;
    std::vector<uint64_t>   compute_variants_to_push;
    std::vector<std::pair<uint64_t, GraphicsRtSignature>> gfx_variants_to_push;
    size_t stat_records = 0u;
    size_t stat_in_manifest = 0u;
    size_t stat_already_done = 0u;
    size_t stat_empty_code = 0u;
    size_t stat_prepromoted_cs = 0u;
    struct PrepromoteMiss {
        uint64_t pso_key;
        uint64_t vs_hash;
        uint64_t new_cs_hash;
    };
    std::vector<PrepromoteMiss> prepromote_misses;
    constexpr size_t kMaxProactiveBatch = 4096u;
    constexpr size_t kMaxProactiveVariants = 4096u;
    auto stage_cached = [&](uint32_t kind, uint64_t h) -> bool {
        if (h == 0u) return true;
        return completed_snap.find(stage_cache_key(kind, h)) != completed_snap.end();
    };
    {
        std::lock_guard lk(pso_mtx_);
        stat_records = records_.size();
        to_push.reserve((std::min)(records_.size(), kMaxProactiveBatch));
        for (auto& [key, rec] : records_) {
            // R3c.1: Pre-promote known VS->CS manifest PSOs BEFORE entering 3D so they
            // load from PipelineLibrary during ModeA instead of compiling online in 3D.
            if (!rec.is_compute && rec.cs_hash == 0u && rec.ms_hash == 0u &&
                rec.ps_hash == 0u && rec.vs_hash != 0u) {
                uint64_t new_cs_hash = 0u;
                if (auto pit = manifest_promoted_cs_.find(key); pit != manifest_promoted_cs_.end() && pit->second != 0u) {
                    new_cs_hash = pit->second;
                } else if (auto vit = manifest_promoted_vs_to_cs_.find(rec.vs_hash);
                           vit != manifest_promoted_vs_to_cs_.end() && vit->second != 0u) {
                    new_cs_hash = vit->second;
                }
                if (new_cs_hash != 0u) {
                    if (auto raw_it = raw_stage_code_.find(rec.vs_hash); raw_it != raw_stage_code_.end() && !raw_it->second.empty()) {
                        raw_stage_code_.try_emplace(new_cs_hash, raw_it->second);
                        rec.is_compute           = true;
                        rec.cs_hash              = new_cs_hash;
                        rec.cs_bytes             = static_cast<uint32_t>(raw_it->second.size());
                        rec.dxil_ready           = false;
                        rec.dxil_failed          = false;
                        rec.enqueued             = false;
                        rec.priority_boosted     = false;
                        rec.compute_pso_inflight = false;
                        rec.cs_dxil.clear();
                        rec.cached_dxil_bytes    = 0u;
                        ++stat_prepromoted_cs;
                    } else {
                        prepromote_misses.push_back({key, rec.vs_hash, new_cs_hash});
                        continue;
                    }
                }
            }
            if (rec.dxil_ready) {
                ++stat_already_done;
                if ((compute_variants_to_push.size() + gfx_variants_to_push.size()) < kMaxProactiveVariants) {
                    if (rec.is_compute) {
                        if (!rec.compute_pso && !rec.compute_pso_inflight) {
                            compute_variants_to_push.push_back(key);
                        }
                    } else {
                        GraphicsRtSignature hint{};
                        bool has_hint = false;
                        if (rec.has_hint_rt_sig) {
                            hint = rec.hint_rt_sig;
                            has_hint = true;
                        } else if (auto mhit = manifest_rt_hints_.find(key); mhit != manifest_rt_hints_.end()) {
                            hint = mhit->second;
                            has_hint = true;
                        }
                        if (has_hint) {
                            const uint64_t sig_h = hint.hash();
                            if (rec.gfx_variants.find(sig_h) == rec.gfx_variants.end() &&
                                rec.variant_inflight.find(sig_h) == rec.variant_inflight.end()) {
                                gfx_variants_to_push.emplace_back(key, hint);
                            }
                        }
                    }
                }
                continue;
            }
            if (to_push.size() >= kMaxProactiveBatch) continue;
            if (rec.enqueued || rec.dxil_failed) {
                ++stat_already_done;
                continue;
            }

            const bool in_manifest = (manifest_pso_keys_.find(key) != manifest_pso_keys_.end());
            if (in_manifest) ++stat_in_manifest;
            const bool all_stages_cached =
                stage_cached(1u, rec.vs_hash) &&
                stage_cached(4u, rec.ms_hash) &&
                stage_cached(2u, rec.ps_hash) &&
                stage_cached(3u, rec.cs_hash);

            if (!in_manifest && !all_stages_cached) continue;

            CompileJob job{};
            job.pso_key     = key;
            job.is_compute  = rec.is_compute;
            job.is_mesh     = rec.is_mesh;
            job.is_cold_job = !all_stages_cached;
            if (rec.has_hint_rt_sig) {
                job.has_hint_rt_sig = true;
                job.hint_rt_sig     = rec.hint_rt_sig;
            } else if (auto mhit = manifest_rt_hints_.find(key); mhit != manifest_rt_hints_.end()) {
                job.has_hint_rt_sig = true;
                job.hint_rt_sig     = mhit->second;
            }
            if (rec.has_blend_desc) {
                job.has_blend_desc   = true;
                job.guest_blend_desc = rec.guest_blend_desc;
            }
            if (rec.has_ds_desc) {
                job.has_ds_desc   = true;
                job.guest_ds_desc = rec.guest_ds_desc;
            }
            auto fill_stage = [&](uint64_t h, uint32_t kind, StagePayload& dst) {
                dst.hash = h;
                dst.stage_kind = kind;
                if (h == 0u) return;
                if (auto rit = raw_stage_code_.find(h); rit != raw_stage_code_.end()) {
                    dst.rdna2_code = rit->second;
                }
                if (kind == 1u) {
                    if (auto fit = raw_stage_fetch_attrs_.find(h); fit != raw_stage_fetch_attrs_.end()) {
                        dst.fetch_attrs = fit->second;
                    }
                }
            };
            fill_stage(rec.vs_hash, 1u, job.vs);
            fill_stage(rec.ms_hash, 4u, job.ms);
            fill_stage(rec.ps_hash, 2u, job.ps);
            fill_stage(rec.cs_hash, 3u, job.cs);

            if (job.vs.rdna2_code.empty() && job.ms.rdna2_code.empty() &&
                job.ps.rdna2_code.empty() && job.cs.rdna2_code.empty()) {
                ++stat_empty_code;
                continue;
            }
            rec.enqueued = true;
            keys_marked.push_back(key);
            to_push.push_back(std::move(job));
        }
    }
    if (!prepromote_misses.empty()) {
        auto& isa_cache = mendoza::shader::IsaCache::instance();
        std::unordered_map<uint64_t, std::vector<uint8_t>> loaded_vs_blobs;
        if (isa_cache.is_initialized()) {
            const auto root = isa_cache.root_dir();
            for (const auto& pm : prepromote_misses) {
                if (loaded_vs_blobs.find(pm.vs_hash) != loaded_vs_blobs.end()) continue;
                char fname[64];
                std::snprintf(fname, sizeof(fname), "isa_%s_%016llx.bin",
                              mendoza::shader::isa_stage_prefix(mendoza::shader::IsaStageKind::Vertex),
                              static_cast<unsigned long long>(pm.vs_hash));
                std::vector<uint8_t> bytes;
                if (mendoza::shader::IsaCache::load_stage_blob(root / fname, bytes) && !bytes.empty()) {
                    loaded_vs_blobs.emplace(pm.vs_hash, std::move(bytes));
                } else {
                    loaded_vs_blobs.emplace(pm.vs_hash, std::vector<uint8_t>{});
                }
            }
        }
        std::lock_guard lk(pso_mtx_);
        for (const auto& pm : prepromote_misses) {
            auto bit = loaded_vs_blobs.find(pm.vs_hash);
            if (bit == loaded_vs_blobs.end() || bit->second.empty()) continue;
            auto rit = records_.find(pm.pso_key);
            if (rit == records_.end()) continue;
            auto& rec = rit->second;
            if (rec.is_compute || rec.cs_hash != 0u || rec.ms_hash != 0u ||
                rec.ps_hash != 0u || rec.vs_hash != pm.vs_hash) {
                continue;
            }
            raw_stage_code_.try_emplace(pm.new_cs_hash, bit->second);
            rec.is_compute           = true;
            rec.cs_hash              = pm.new_cs_hash;
            rec.cs_bytes             = static_cast<uint32_t>(bit->second.size());
            rec.dxil_ready           = false;
            rec.dxil_failed          = false;
            rec.enqueued             = false;
            rec.priority_boosted     = false;
            rec.compute_pso_inflight = false;
            rec.cs_dxil.clear();
            rec.cs_dxil.shrink_to_fit();
            rec.cached_dxil_bytes    = 0u;
            ++stat_prepromoted_cs;
            if (to_push.size() < kMaxProactiveBatch) {
                CompileJob job{};
                job.pso_key        = pm.pso_key;
                job.is_compute     = true;
                job.is_mesh        = false;
                job.is_cold_job    = !stage_cached(3u, pm.new_cs_hash);
                job.cs.hash        = pm.new_cs_hash;
                job.cs.stage_kind  = 3u;
                job.cs.rdna2_code  = bit->second;
                rec.enqueued = true;
                keys_marked.push_back(pm.pso_key);
                to_push.push_back(std::move(job));
            }
        }
    }

    uint64_t variants_pushed = 0u;
    for (uint64_t k : compute_variants_to_push) {
        enqueue_compute_pso_on_demand(k);
        ++variants_pushed;
    }
    for (const auto& [k, hint] : gfx_variants_to_push) {
        enqueue_variant_on_demand(k, hint);
        ++variants_pushed;
    }

    if (to_push.empty()) {
        spdlog::info("[Dx12Pipeline] Proactive post-Bink2 prewarm enqueued 0 PSOs + {} native variants (cs={}, gfx={}, preprom={}, records={}, in_manifest={}, done={}, empty_code={}, manifest_keys={}, cached_stages={})",
                     variants_pushed, compute_variants_to_push.size(), gfx_variants_to_push.size(),
                     stat_prepromoted_cs, stat_records, stat_in_manifest, stat_already_done, stat_empty_code,
                     manifest_pso_keys_.size(), completed_snap.size());
        return variants_pushed;
    }

    uint64_t actually_pushed = 0u;
    std::vector<uint64_t> unmark_keys;
    {
        std::lock_guard ilk(isa_persist_mtx_);
        for (const auto& j : to_push) {
            if (j.vs.hash != 0u && !j.vs.rdna2_code.empty()) queue_stage_isa_persist_locked(1u, j.vs.hash);
            if (j.ms.hash != 0u && !j.ms.rdna2_code.empty()) queue_stage_isa_persist_locked(4u, j.ms.hash);
            if (j.ps.hash != 0u && !j.ps.rdna2_code.empty()) queue_stage_isa_persist_locked(2u, j.ps.hash);
            if (j.cs.hash != 0u && !j.cs.rdna2_code.empty()) queue_stage_isa_persist_locked(3u, j.cs.hash);
        }
    }
    {
        std::lock_guard lk(queue_mtx_);
        for (size_t i = 0; i < to_push.size(); ++i) {
            if (jobs_.size() >= kMaxPendingJobs) {
                unmark_keys.push_back(keys_marked[i]);
                continue;
            }
            jobs_.push_back(std::move(to_push[i]));
            pso_compiling_.fetch_add(1, std::memory_order_relaxed);
            ++actually_pushed;
        }
        ++queue_epoch_;
    }
    if (!unmark_keys.empty()) {
        std::lock_guard lk(pso_mtx_);
        for (uint64_t k : unmark_keys) {
            if (auto it = records_.find(k); it != records_.end()) {
                it->second.enqueued = false;
            }
        }
    }
    if (actually_pushed > 0u || variants_pushed > 0u) {
        queue_cv_.notify_all();
        spdlog::info("[Dx12Pipeline] Proactive post-Bink2 prewarm enqueued {} PSOs + {} native variants (cs={}, gfx={}, manifest_keys={}, cached_stages={})",
                     actually_pushed, variants_pushed, compute_variants_to_push.size(),
                     gfx_variants_to_push.size(), manifest_pso_keys_.size(), completed_snap.size());
    }
    return actually_pushed + variants_pushed;
}

void Dx12PipelineManager::set_loading_gate_turbo(bool active) {
    gate_turbo_active_.store(active, std::memory_order_release);
    const uint32_t giant_slots = active ? kTurboMaxGiantDxcSlots : 1u;
    mendoza::shader::DxilCompiler::instance().set_max_concurrent_giants(giant_slots);
    if (!active && dirty_stores_pending_.load(std::memory_order_relaxed) > 0u) {
        async_flush_requested_.store(true, std::memory_order_release);
    }
    {
        std::lock_guard lk(queue_mtx_);
        ++queue_epoch_;
    }
    queue_cv_.notify_all();
    spdlog::info("[Dx12Pipeline] LoadingGate Turbo {} (giant_slots={})",
                 active ? "ENABLED" : "DISABLED", giant_slots);
}

} // namespace mendoza::gpu

#pragma once
// ============================================================================
//  Mendoza | GTA VI — Shared DX12 PSO Descriptors, Sanitizers & Lib Keys
//  Single source of truth shared between runtime Dx12PipelineManager and
//  offline mendoza_shader_precompile (--bake-pso) to guarantee 100% bit-exact
//  ID3D12PipelineLibrary1 compatibility.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d12.h>

#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/rdna2/rdna2_decoder.h"
#include "shader_dxil/rdna2/rdna2_pso_parser.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>
#include <vector>

namespace mendoza::gpu::pso_shared {

// R3c Bloque 1: 2048 MB cap for ID3D12PipelineLibrary1 (supports 4084+ full PSOs).
inline constexpr uint64_t kMaxPipelineLibraryBytes = 2048ULL * 1024ULL * 1024ULL;

// Fase 1 Bloque 1.1: Atomic write helper (CreateFileW -> WriteFile -> FlushFileBuffers -> MoveFileExW).
inline bool atomic_write_file_w(const std::filesystem::path& dst,
                                const void* data,
                                size_t size,
                                DWORD* out_last_err = nullptr) noexcept {
    if (out_last_err) *out_last_err = ERROR_SUCCESS;
    if (dst.empty() || (size > 0u && !data)) {
        if (out_last_err) *out_last_err = ERROR_INVALID_PARAMETER;
        return false;
    }
    std::error_code ec;
    if (dst.has_parent_path()) {
        std::filesystem::create_directories(dst.parent_path(), ec);
    }
    static std::atomic<uint64_t> s_atomic_tmp_seq{0};
    const uint64_t seq = s_atomic_tmp_seq.fetch_add(1u, std::memory_order_relaxed);
    wchar_t suffix[96]{};
    swprintf_s(suffix, L".tmp.%lu.%lu.%llu",
               GetCurrentProcessId(), GetCurrentThreadId(),
               static_cast<unsigned long long>(seq));
    std::filesystem::path tmp = dst;
    tmp += suffix;

    HANDLE hFile = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        if (out_last_err) *out_last_err = GetLastError();
        return false;
    }

    const auto* ptr = static_cast<const uint8_t*>(data);
    size_t remaining = size;
    bool write_ok = true;
    while (remaining > 0u) {
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(remaining, 64u * 1024u * 1024u));
        DWORD written = 0u;
        if (!WriteFile(hFile, ptr, chunk, &written, nullptr) || written == 0u) {
            if (out_last_err) *out_last_err = GetLastError();
            write_ok = false;
            break;
        }
        ptr += written;
        remaining -= written;
    }
    if (write_ok && !FlushFileBuffers(hFile)) {
        if (out_last_err) *out_last_err = GetLastError();
        write_ok = false;
    }
    CloseHandle(hFile);

    if (!write_ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }

    if (!MoveFileExW(tmp.c_str(), dst.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (out_last_err) *out_last_err = GetLastError();
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// Canonical RT signature layout shared between runtime GraphicsRtSignature and
// offline OfflineRtSignature so sig_h is bit-for-bit identical.
struct CanonicalRtSignature {
    uint8_t     num_rtvs       = 0;
    uint8_t     topo_type      = static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    uint8_t     sample_count   = 1;
    uint8_t     is_rectlist    = 0;
    DXGI_FORMAT rtv_formats[8] = {
        DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN,
        DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN
    };
    DXGI_FORMAT dsv_format     = DXGI_FORMAT_UNKNOWN;
};

inline uint64_t fnv1a_bytes(const void* data, size_t len, uint64_t seed = 14695981039346656037ULL) noexcept {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

inline uint64_t hash_blend_desc(const D3D12_BLEND_DESC& b) noexcept {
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

inline uint64_t hash_ds_desc(const D3D12_DEPTH_STENCIL_DESC& d) noexcept {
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

inline std::wstring make_lib_key_w(const char* prefix, uint64_t a, uint64_t b, uint64_t c = 0u) {
    uint32_t stage_abi = mendoza::shader::current_lifter_abi_hash();
    if (prefix && prefix[0] == 'M') {
        stage_abi = mendoza::shader::current_lifter_abi_hash_for_profile("ms_6_6");
    } else if (prefix && prefix[0] == 'C') {
        stage_abi = mendoza::shader::current_lifter_abi_hash_for_profile("cs_6_6");
    } else if (prefix && (prefix[0] == 'G' || prefix[0] == 'V' || prefix[0] == 'P')) {
        stage_abi = mendoza::shader::current_lifter_abi_hash_for_profile("vs_6_6");
    }
    wchar_t buf[144]{};
    if (c != 0u) {
        swprintf_s(buf, L"%hs_%08X_%016llX_%016llX_%016llX",
                   prefix,
                   stage_abi,
                   static_cast<unsigned long long>(a),
                   static_cast<unsigned long long>(b),
                   static_cast<unsigned long long>(c));
    } else {
        swprintf_s(buf, L"%hs_%08X_%016llX_%016llX",
                   prefix,
                   stage_abi,
                   static_cast<unsigned long long>(a),
                   static_cast<unsigned long long>(b));
    }
    return buf;
}

inline std::wstring apply_a8_key_suffix(const std::wstring& lib_name, bool has_a8_rtv) {
    return (has_a8_rtv && !lib_name.empty()) ? (lib_name + L"_A8B1") : lib_name;
}

inline uint64_t compute_pso_state_key_h(const D3D12_BLEND_DESC& sanitized_blend,
                                        const D3D12_DEPTH_STENCIL_DESC& sanitized_ds) noexcept {
    const uint64_t bh = hash_blend_desc(sanitized_blend);
    const uint64_t dh = hash_ds_desc(sanitized_ds);
    uint64_t h = dh;
    h ^= bh + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h ? h : 1ULL;
}

inline std::wstring apply_state_key_suffix(const std::wstring& lib_name,
                                           const D3D12_BLEND_DESC& sanitized_blend,
                                           const D3D12_DEPTH_STENCIL_DESC& sanitized_ds) {
    if (lib_name.empty()) return lib_name;
    wchar_t buf[32]{};
    swprintf_s(buf, L"_S%016llX",
               static_cast<unsigned long long>(compute_pso_state_key_h(sanitized_blend, sanitized_ds)));
    return lib_name + buf;
}

inline HRESULT create_global_bindless_root_signature(ID3D12Device* dev,
                                                     ID3D12RootSignature** out_rs,
                                                     std::string* out_err = nullptr) {
    if (!dev || !out_rs) return E_INVALIDARG;
    *out_rs = nullptr;

    // Global SM 6.6+ Root Signature (total cost: 32 + 4*2 + 2*2 = 44 DWORDs <= 64 DWORDs):
    //   Param 0    : 32 Root Constants (b0, space0) — RDNA2 user-SGPRs + draw/indirect meta
    //   Param 1..4 : 4 Root CBVs (b1..b4, space0)
    //   Param 5    : Root SRV (t0, space0) — global bindless VA->heap_idx table
    //   Param 6    : Root UAV (u0, space0) — indirect args / auxiliary output
    D3D12_ROOT_PARAMETER1 params[7]{};

    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 32;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    for (UINT i = 0; i < 4; ++i) {
        params[1 + i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1 + i].Descriptor.ShaderRegister = 1 + i;
        params[1 + i].Descriptor.RegisterSpace = 0;
        params[1 + i].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
        params[1 + i].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    }

    params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[5].Descriptor.ShaderRegister = 0;
    params[5].Descriptor.RegisterSpace = 0;
    params[5].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[5].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[6].Descriptor.ShaderRegister = 0;
    params[6].Descriptor.RegisterSpace = 0;
    params[6].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[6].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    rs_desc.Desc_1_1.NumParameters = static_cast<UINT>(std::size(params));
    rs_desc.Desc_1_1.pParameters = params;
    rs_desc.Desc_1_1.NumStaticSamplers = 0;
    rs_desc.Desc_1_1.pStaticSamplers = nullptr;
    rs_desc.Desc_1_1.Flags =
        D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
        D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED;

    ID3DBlob* sig_blob = nullptr;
    ID3DBlob* err_blob = nullptr;
    HRESULT hr = D3D12SerializeVersionedRootSignature(&rs_desc, &sig_blob, &err_blob);
    if (FAILED(hr) || !sig_blob) {
        if (out_err) {
            *out_err = (err_blob && err_blob->GetBufferPointer())
                ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()))
                : std::string("<none>");
        }
        if (err_blob) err_blob->Release();
        if (sig_blob) sig_blob->Release();
        return FAILED(hr) ? hr : E_FAIL;
    }

    hr = dev->CreateRootSignature(0, sig_blob->GetBufferPointer(), sig_blob->GetBufferSize(),
                                  IID_PPV_ARGS(out_rs));
    sig_blob->Release();
    if (err_blob) err_blob->Release();
    return hr;
}

inline DXGI_FORMAT sanitize_rtv_format(DXGI_FORMAT fmt) noexcept {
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

inline DXGI_FORMAT sanitize_dsv_format(DXGI_FORMAT fmt) noexcept {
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

inline D3D12_PRIMITIVE_TOPOLOGY_TYPE sanitize_cache_topo_type(uint8_t raw) noexcept {
    switch (static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(raw)) {
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT:    return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE:     return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH:    return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        default:                                     return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

inline UINT sanitize_sample_count(uint8_t raw) noexcept {
    return (raw == 1u || raw == 2u || raw == 4u || raw == 8u) ? static_cast<UINT>(raw) : 1u;
}

inline bool is_integer_rtv_format(DXGI_FORMAT fmt) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R32G32B32A32_UINT:
        case DXGI_FORMAT_R32G32B32A32_SINT:
        case DXGI_FORMAT_R32G32B32_UINT:
        case DXGI_FORMAT_R32G32B32_SINT:
        case DXGI_FORMAT_R16G16B16A16_UINT:
        case DXGI_FORMAT_R16G16B16A16_SINT:
        case DXGI_FORMAT_R32G32_UINT:
        case DXGI_FORMAT_R32G32_SINT:
        case DXGI_FORMAT_R10G10B10A2_UINT:
        case DXGI_FORMAT_R8G8B8A8_UINT:
        case DXGI_FORMAT_R8G8B8A8_SINT:
        case DXGI_FORMAT_R16G16_UINT:
        case DXGI_FORMAT_R16G16_SINT:
        case DXGI_FORMAT_R32_UINT:
        case DXGI_FORMAT_R32_SINT:
        case DXGI_FORMAT_R8G8_UINT:
        case DXGI_FORMAT_R8G8_SINT:
        case DXGI_FORMAT_R16_UINT:
        case DXGI_FORMAT_R16_SINT:
        case DXGI_FORMAT_R8_UINT:
        case DXGI_FORMAT_R8_SINT:
            return true;
        default:
            return false;
    }
}

inline D3D12_BLEND sanitize_color_blend_factor(D3D12_BLEND b, D3D12_BLEND fallback, bool allow_dual_src) noexcept {
    switch (b) {
        case D3D12_BLEND_ZERO:
        case D3D12_BLEND_ONE:
        case D3D12_BLEND_SRC_COLOR:
        case D3D12_BLEND_INV_SRC_COLOR:
        case D3D12_BLEND_SRC_ALPHA:
        case D3D12_BLEND_INV_SRC_ALPHA:
        case D3D12_BLEND_DEST_ALPHA:
        case D3D12_BLEND_INV_DEST_ALPHA:
        case D3D12_BLEND_DEST_COLOR:
        case D3D12_BLEND_INV_DEST_COLOR:
        case D3D12_BLEND_SRC_ALPHA_SAT:
        case D3D12_BLEND_BLEND_FACTOR:
        case D3D12_BLEND_INV_BLEND_FACTOR:
            return b;
        case D3D12_BLEND_SRC1_COLOR:
            return allow_dual_src ? b : D3D12_BLEND_SRC_COLOR;
        case D3D12_BLEND_INV_SRC1_COLOR:
            return allow_dual_src ? b : D3D12_BLEND_INV_SRC_COLOR;
        case D3D12_BLEND_SRC1_ALPHA:
            return allow_dual_src ? b : D3D12_BLEND_SRC_ALPHA;
        case D3D12_BLEND_INV_SRC1_ALPHA:
            return allow_dual_src ? b : D3D12_BLEND_INV_SRC_ALPHA;
        default:
            return fallback;
    }
}

inline D3D12_BLEND sanitize_alpha_blend_factor(D3D12_BLEND b, D3D12_BLEND fallback, bool allow_dual_src) noexcept {
    switch (b) {
        case D3D12_BLEND_ZERO:
        case D3D12_BLEND_ONE:
        case D3D12_BLEND_SRC_ALPHA:
        case D3D12_BLEND_INV_SRC_ALPHA:
        case D3D12_BLEND_DEST_ALPHA:
        case D3D12_BLEND_INV_DEST_ALPHA:
        case D3D12_BLEND_SRC_ALPHA_SAT:
        case D3D12_BLEND_BLEND_FACTOR:
        case D3D12_BLEND_INV_BLEND_FACTOR:
            return b;
        case D3D12_BLEND_SRC1_ALPHA:
            return allow_dual_src ? b : D3D12_BLEND_SRC_ALPHA;
        case D3D12_BLEND_INV_SRC1_ALPHA:
            return allow_dual_src ? b : D3D12_BLEND_INV_SRC_ALPHA;
        default:
            return fallback;
    }
}

inline D3D12_BLEND map_color_to_alpha_blend_factor(D3D12_BLEND b, D3D12_BLEND fallback, bool allow_dual_src) noexcept {
    switch (b) {
        case D3D12_BLEND_SRC_COLOR:      return D3D12_BLEND_SRC_ALPHA;
        case D3D12_BLEND_INV_SRC_COLOR:  return D3D12_BLEND_INV_SRC_ALPHA;
        case D3D12_BLEND_DEST_COLOR:     return D3D12_BLEND_DEST_ALPHA;
        case D3D12_BLEND_INV_DEST_COLOR: return D3D12_BLEND_INV_DEST_ALPHA;
        case D3D12_BLEND_SRC1_COLOR:     return allow_dual_src ? D3D12_BLEND_SRC1_ALPHA : D3D12_BLEND_SRC_ALPHA;
        case D3D12_BLEND_INV_SRC1_COLOR: return allow_dual_src ? D3D12_BLEND_INV_SRC1_ALPHA : D3D12_BLEND_INV_SRC_ALPHA;
        default:                         return sanitize_alpha_blend_factor(b, fallback, allow_dual_src);
    }
}

inline D3D12_BLEND_OP sanitize_blend_op(D3D12_BLEND_OP op) noexcept {
    const uint32_t v = static_cast<uint32_t>(op);
    return (v >= 1u && v <= 5u) ? op : D3D12_BLEND_OP_ADD;
}

inline D3D12_BLEND_DESC make_default_opaque_blend_desc() noexcept {
    D3D12_BLEND_DESC blend{};
    blend.AlphaToCoverageEnable = FALSE;
    blend.IndependentBlendEnable = FALSE;
    for (UINT i = 0; i < 8u; ++i) {
        auto& rt = blend.RenderTarget[i];
        rt.BlendEnable = FALSE;
        rt.LogicOpEnable = FALSE;
        rt.SrcBlend = D3D12_BLEND_ONE;
        rt.DestBlend = D3D12_BLEND_ZERO;
        rt.BlendOp = D3D12_BLEND_OP_ADD;
        rt.SrcBlendAlpha = D3D12_BLEND_ONE;
        rt.DestBlendAlpha = D3D12_BLEND_ZERO;
        rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        rt.LogicOp = D3D12_LOGIC_OP_NOOP;
        rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    }
    return blend;
}

inline D3D12_BLEND_DESC sanitize_blend_desc(const D3D12_BLEND_DESC* src_opt,
                                            const DXGI_FORMAT rtv_formats[8],
                                            UINT num_rtvs) noexcept {
    if (!src_opt || num_rtvs == 0u) {
        return make_default_opaque_blend_desc();
    }

    const D3D12_BLEND_DESC& src = *src_opt;
    D3D12_BLEND_DESC dst = make_default_opaque_blend_desc();
    dst.AlphaToCoverageEnable = src.AlphaToCoverageEnable ? TRUE : FALSE;
    dst.IndependentBlendEnable = src.IndependentBlendEnable ? TRUE : FALSE;

    constexpr bool kAllowDualSrc = false;

    bool any_non_zero_mask = false;
    bool any_blend_enabled = false;
    const UINT active_count = (std::min<UINT>)(num_rtvs, 8u);
    const UINT copy_limit = dst.IndependentBlendEnable ? 8u : 1u;

    for (UINT i = 0; i < 8u; ++i) {
        const auto& s = (i < copy_limit) ? src.RenderTarget[i] : src.RenderTarget[0];
        auto& d = dst.RenderTarget[i];
        d.LogicOpEnable = FALSE;
        d.LogicOp = D3D12_LOGIC_OP_NOOP;
        d.RenderTargetWriteMask = static_cast<UINT8>(s.RenderTargetWriteMask & 0xFu);
        if (i < active_count && d.RenderTargetWriteMask != 0u) {
            any_non_zero_mask = true;
        }
        if (s.BlendEnable) {
            d.BlendEnable    = TRUE;
            d.SrcBlend       = sanitize_color_blend_factor(s.SrcBlend, D3D12_BLEND_SRC_ALPHA, kAllowDualSrc);
            d.DestBlend      = sanitize_color_blend_factor(s.DestBlend, D3D12_BLEND_INV_SRC_ALPHA, kAllowDualSrc);
            d.BlendOp        = sanitize_blend_op(s.BlendOp);
            d.SrcBlendAlpha  = sanitize_alpha_blend_factor(s.SrcBlendAlpha, D3D12_BLEND_ONE, kAllowDualSrc);
            d.DestBlendAlpha = sanitize_alpha_blend_factor(s.DestBlendAlpha, D3D12_BLEND_INV_SRC_ALPHA, kAllowDualSrc);
            d.BlendOpAlpha   = sanitize_blend_op(s.BlendOpAlpha);
            if (i < active_count) any_blend_enabled = true;
        } else {
            d.BlendEnable    = FALSE;
            d.SrcBlend       = D3D12_BLEND_ONE;
            d.DestBlend      = D3D12_BLEND_ZERO;
            d.BlendOp        = D3D12_BLEND_OP_ADD;
            d.SrcBlendAlpha  = D3D12_BLEND_ONE;
            d.DestBlendAlpha = D3D12_BLEND_ZERO;
            d.BlendOpAlpha   = D3D12_BLEND_OP_ADD;
        }
    }

    if (!any_non_zero_mask && !any_blend_enabled) {
        for (UINT i = 0; i < 8u; ++i) {
            dst.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
    }

    bool has_int_rt = false;
    for (UINT i = 0; i < active_count; ++i) {
        if (is_integer_rtv_format(rtv_formats[i])) {
            has_int_rt = true;
            break;
        }
    }
    if (has_int_rt) {
        if (!dst.IndependentBlendEnable && dst.RenderTarget[0].BlendEnable) {
            dst.IndependentBlendEnable = TRUE;
            for (UINT i = 1; i < 8u; ++i) {
                dst.RenderTarget[i] = dst.RenderTarget[0];
            }
        }
        for (UINT i = 0; i < active_count; ++i) {
            if (is_integer_rtv_format(rtv_formats[i])) {
                dst.RenderTarget[i].BlendEnable = FALSE;
                dst.RenderTarget[i].SrcBlend = D3D12_BLEND_ONE;
                dst.RenderTarget[i].DestBlend = D3D12_BLEND_ZERO;
                dst.RenderTarget[i].BlendOp = D3D12_BLEND_OP_ADD;
                dst.RenderTarget[i].SrcBlendAlpha = D3D12_BLEND_ONE;
                dst.RenderTarget[i].DestBlendAlpha = D3D12_BLEND_ZERO;
                dst.RenderTarget[i].BlendOpAlpha = D3D12_BLEND_OP_ADD;
            }
        }
    }

    bool has_a8_rt = false;
    for (UINT i = 0; i < active_count; ++i) {
        if (rtv_formats[i] == DXGI_FORMAT_A8_UNORM) {
            has_a8_rt = true;
            break;
        }
    }
    if (has_a8_rt) {
        if (!dst.IndependentBlendEnable && active_count > 1u) {
            dst.IndependentBlendEnable = TRUE;
            for (UINT i = 1; i < 8u; ++i) {
                dst.RenderTarget[i] = dst.RenderTarget[0];
            }
        }
        for (UINT i = 0; i < active_count; ++i) {
            if (rtv_formats[i] != DXGI_FORMAT_A8_UNORM) continue;
            auto& rt = dst.RenderTarget[i];
            if ((rt.RenderTargetWriteMask & D3D12_COLOR_WRITE_ENABLE_RED) != 0u &&
                (rt.RenderTargetWriteMask & D3D12_COLOR_WRITE_ENABLE_ALPHA) == 0u) {
                rt.RenderTargetWriteMask |= D3D12_COLOR_WRITE_ENABLE_ALPHA;
            }
            if (rt.BlendEnable &&
                rt.SrcBlendAlpha == D3D12_BLEND_ZERO &&
                rt.DestBlendAlpha == D3D12_BLEND_ONE &&
                rt.BlendOpAlpha == D3D12_BLEND_OP_ADD &&
                (rt.SrcBlend != D3D12_BLEND_ZERO ||
                 rt.DestBlend != D3D12_BLEND_ONE ||
                 rt.BlendOp != D3D12_BLEND_OP_ADD)) {
                rt.SrcBlendAlpha  = map_color_to_alpha_blend_factor(rt.SrcBlend, D3D12_BLEND_ONE, kAllowDualSrc);
                rt.DestBlendAlpha = map_color_to_alpha_blend_factor(rt.DestBlend, D3D12_BLEND_INV_SRC_ALPHA, kAllowDualSrc);
                rt.BlendOpAlpha   = sanitize_blend_op(rt.BlendOp);
            }
        }
    }

    return dst;
}

inline bool dsv_format_has_stencil(DXGI_FORMAT fmt) noexcept {
    return fmt == DXGI_FORMAT_D24_UNORM_S8_UINT ||
           fmt == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
}

inline D3D12_COMPARISON_FUNC sanitize_comparison_func(D3D12_COMPARISON_FUNC f, D3D12_COMPARISON_FUNC fallback) noexcept {
    const uint32_t v = static_cast<uint32_t>(f);
    return (v >= 1u && v <= 8u) ? f : fallback;
}

inline D3D12_STENCIL_OP sanitize_stencil_op(D3D12_STENCIL_OP op) noexcept {
    const uint32_t v = static_cast<uint32_t>(op);
    return (v >= 1u && v <= 8u) ? op : D3D12_STENCIL_OP_KEEP;
}

inline D3D12_DEPTH_STENCIL_DESC make_disabled_depth_stencil_desc() noexcept {
    D3D12_DEPTH_STENCIL_DESC ds{};
    ds.DepthEnable = FALSE;
    ds.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    ds.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    ds.StencilEnable = FALSE;
    ds.StencilReadMask = D3D12_DEFAULT_STENCIL_READ_MASK;
    ds.StencilWriteMask = D3D12_DEFAULT_STENCIL_WRITE_MASK;
    ds.FrontFace = {
        D3D12_STENCIL_OP_KEEP,
        D3D12_STENCIL_OP_KEEP,
        D3D12_STENCIL_OP_KEEP,
        D3D12_COMPARISON_FUNC_ALWAYS
    };
    ds.BackFace = ds.FrontFace;
    return ds;
}

inline D3D12_DEPTH_STENCIL_DESC sanitize_depth_stencil_desc(const D3D12_DEPTH_STENCIL_DESC* src_opt,
                                                            DXGI_FORMAT dsv_fmt) noexcept {
    D3D12_DEPTH_STENCIL_DESC dst = make_disabled_depth_stencil_desc();
    if (!src_opt || dsv_fmt == DXGI_FORMAT_UNKNOWN) {
        return dst;
    }

    const D3D12_DEPTH_STENCIL_DESC& src = *src_opt;
    dst.DepthEnable = src.DepthEnable ? TRUE : FALSE;
    if (dst.DepthEnable) {
        const uint32_t wm = static_cast<uint32_t>(src.DepthWriteMask);
        dst.DepthWriteMask = (wm == static_cast<uint32_t>(D3D12_DEPTH_WRITE_MASK_ALL))
            ? D3D12_DEPTH_WRITE_MASK_ALL
            : D3D12_DEPTH_WRITE_MASK_ZERO;
        dst.DepthFunc = sanitize_comparison_func(src.DepthFunc, D3D12_COMPARISON_FUNC_LESS_EQUAL);
    }

    if (src.StencilEnable && dsv_format_has_stencil(dsv_fmt)) {
        dst.StencilEnable    = TRUE;
        dst.StencilReadMask  = src.StencilReadMask;
        dst.StencilWriteMask = src.StencilWriteMask;
        dst.FrontFace.StencilFailOp      = sanitize_stencil_op(src.FrontFace.StencilFailOp);
        dst.FrontFace.StencilDepthFailOp = sanitize_stencil_op(src.FrontFace.StencilDepthFailOp);
        dst.FrontFace.StencilPassOp      = sanitize_stencil_op(src.FrontFace.StencilPassOp);
        dst.FrontFace.StencilFunc        = sanitize_comparison_func(src.FrontFace.StencilFunc, D3D12_COMPARISON_FUNC_ALWAYS);
        dst.BackFace.StencilFailOp       = sanitize_stencil_op(src.BackFace.StencilFailOp);
        dst.BackFace.StencilDepthFailOp  = sanitize_stencil_op(src.BackFace.StencilDepthFailOp);
        dst.BackFace.StencilPassOp       = sanitize_stencil_op(src.BackFace.StencilPassOp);
        dst.BackFace.StencilFunc         = sanitize_comparison_func(src.BackFace.StencilFunc, D3D12_COMPARISON_FUNC_ALWAYS);
    }
    return dst;
}

template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename Inner>
struct alignas(void*) PsoStreamSubobject {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
    Inner inner{};
};

struct MeshPsoStream {
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root_sig;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, D3D12_SHADER_BYTECODE> as;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> ms;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> ps;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sample_mask;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> rast;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depth_stencil;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE> primitive_topology;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> rtv_formats;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> dsv_format;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> sample_desc;

    MeshPsoStream() noexcept {
        std::memset(this, 0, sizeof(*this));
        root_sig.type           = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE;
        as.type                 = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS;
        ms.type                 = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS;
        ps.type                 = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS;
        blend.type              = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND;
        sample_mask.type        = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK;
        rast.type               = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER;
        depth_stencil.type      = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL;
        primitive_topology.type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY;
        primitive_topology.inner = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        rtv_formats.type        = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS;
        dsv_format.type         = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT;
        sample_desc.type        = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC;
    }
};

inline uint8_t compute_vs_param_count(const std::vector<uint8_t>& code) {
    if (code.empty()) return 0u;
    mendoza::gpu::rdna2::XboxShaderStageInfo info{};
    info.stage = mendoza::gpu::rdna2::ShaderStage::Vertex;
    info.code_ptr = code.data();
    info.code_size = code.size();
    info.prologue_bytes = mendoza::gpu::rdna2::detect_xbox_shader_prologue(code.data(), code.size());
    mendoza::gpu::rdna2::Rdna2DecodedProgram decoded{};
    if (!mendoza::gpu::rdna2::decode_rdna2_shader(info, decoded)) return 0u;
    uint32_t max_param = 0u;
    for (uint32_t i = 0; i < 16u; ++i) {
        if ((decoded.param_export_mask & (1u << i)) != 0u) {
            max_param = i + 1u;
        }
    }
    return static_cast<uint8_t>(max_param);
}

inline std::string build_rectlist_gs_hlsl(uint8_t clamped_param_count) {
    std::ostringstream os;
    os << "struct GSIO {\n"
       << "    float4 pos : SV_Position;\n";
    for (uint8_t k = 0; k < clamped_param_count; ++k) {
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
    for (uint8_t k = 0; k < clamped_param_count; ++k) {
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
    return os.str();
}

inline uint64_t rectlist_gs_shader_hash(uint8_t clamped_param_count) noexcept {
    return 0x524543544C535500ULL | static_cast<uint64_t>(clamped_param_count);
}

// ============================================================================
//  v0.12 Fase 3 Bloque 2: Shared RT signature validation, runtime PSO variants
//  persistence (cache/runtime_pso_variants.bin) and shared .stamp computation.
// ============================================================================

inline bool is_valid_rt_sig_hint(uint8_t num_rtvs,
                                 uint8_t topo_type,
                                 const DXGI_FORMAT rtv_formats[8],
                                 DXGI_FORMAT dsv_format) noexcept {
    if (topo_type > 4u || num_rtvs > 8u) return false;
    bool has_valid_rtv = false;
    if (rtv_formats) {
        for (uint8_t i = 0; i < num_rtvs; ++i) {
            if (sanitize_rtv_format(rtv_formats[i]) != DXGI_FORMAT_UNKNOWN) {
                has_valid_rtv = true;
                break;
            }
        }
    }
    const bool has_valid_dsv = (sanitize_dsv_format(dsv_format) != DXGI_FORMAT_UNKNOWN);
    return has_valid_rtv || has_valid_dsv;
}

inline bool is_manifest_entry_rt_corrupt(uint8_t num_rtvs,
                                          uint8_t topo_type,
                                          const uint32_t rtv_formats[8],
                                          uint32_t dsv_format,
                                          uint64_t ps_hash) noexcept {
    if (topo_type > 4u) return true;
    if (num_rtvs > 8u) return true;
    if (num_rtvs > 0u && ps_hash == 0u && rtv_formats && rtv_formats[0] == 0u) return true;
    DXGI_FORMAT fmts[8]{};
    for (uint8_t i = 0; i < 8u; ++i) {
        fmts[i] = rtv_formats ? static_cast<DXGI_FORMAT>(rtv_formats[i]) : DXGI_FORMAT_UNKNOWN;
    }
    return !is_valid_rt_sig_hint(num_rtvs, topo_type, fmts, static_cast<DXGI_FORMAT>(dsv_format));
}

inline constexpr uint32_t kRuntimeVariantsMagic      = 0x564F5350u; // "PSOV"
inline constexpr uint32_t kRuntimeVariantsVersion    = 1u;
inline constexpr uint32_t kRuntimeVariantFlagMesh    = 1u << 0;
inline constexpr uint32_t kRuntimeVariantFlagRect    = 1u << 1;
inline constexpr uint32_t kRuntimeVariantFlagBlend   = 1u << 2;
inline constexpr uint32_t kRuntimeVariantFlagDs      = 1u << 3;

#pragma pack(push, 1)
struct RuntimePsoVariantHeader {
    uint32_t magic   = kRuntimeVariantsMagic;
    uint32_t version = kRuntimeVariantsVersion;
    uint32_t count   = 0;
    uint32_t reserved = 0;
};

struct RuntimePsoVariantRecord {
    uint64_t                 pso_key      = 0;
    uint64_t                 sig_hash     = 0;
    uint64_t                 blend_hash   = 0;
    uint64_t                 ds_hash      = 0;
    uint32_t                 flags        = 0;
    uint8_t                  num_rtvs     = 0;
    uint8_t                  topo_type    = static_cast<uint8_t>(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    uint8_t                  sample_count = 1;
    uint8_t                  is_rectlist  = 0;
    uint32_t                 rtv_formats[8]{};
    uint32_t                 dsv_format   = 0;
    D3D12_BLEND_DESC         blend_desc{};
    D3D12_DEPTH_STENCIL_DESC ds_desc{};
};
#pragma pack(pop)

inline uint64_t runtime_variant_dedup_key(const RuntimePsoVariantRecord& r) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(r.pso_key);
    mix(r.sig_hash);
    mix(r.flags & (kRuntimeVariantFlagMesh | kRuntimeVariantFlagRect | kRuntimeVariantFlagBlend | kRuntimeVariantFlagDs));
    if ((r.flags & kRuntimeVariantFlagBlend) != 0u) mix(r.blend_hash);
    if ((r.flags & kRuntimeVariantFlagDs) != 0u) mix(r.ds_hash);
    return h;
}

inline std::vector<RuntimePsoVariantRecord> load_runtime_pso_variants(const std::filesystem::path& path) {
    std::vector<RuntimePsoVariantRecord> out;
    if (path.empty()) return out;
    std::error_code ec;
    const auto sz = std::filesystem::file_size(path, ec);
    if (ec || sz < sizeof(RuntimePsoVariantHeader)) return out;
    if (sz > 128ULL * 1024ULL * 1024ULL) return out;

    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return out;

    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    size_t read_total = 0;
    bool ok = true;
    while (read_total < buf.size()) {
        const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(buf.size() - read_total, 32u * 1024u * 1024u));
        DWORD got = 0;
        if (!ReadFile(hFile, buf.data() + read_total, chunk, &got, nullptr) || got == 0) {
            ok = false;
            break;
        }
        read_total += got;
    }
    CloseHandle(hFile);
    if (!ok || read_total < sizeof(RuntimePsoVariantHeader)) return out;

    RuntimePsoVariantHeader hdr{};
    std::memcpy(&hdr, buf.data(), sizeof(hdr));
    if (hdr.magic != kRuntimeVariantsMagic || hdr.version != kRuntimeVariantsVersion) return out;
    const size_t expected = sizeof(hdr) + static_cast<size_t>(hdr.count) * sizeof(RuntimePsoVariantRecord);
    if (expected > buf.size()) return out;

    out.resize(hdr.count);
    if (hdr.count > 0u) {
        std::memcpy(out.data(), buf.data() + sizeof(hdr),
                    static_cast<size_t>(hdr.count) * sizeof(RuntimePsoVariantRecord));
    }
    return out;
}

inline bool save_runtime_pso_variants_atomic(const std::filesystem::path& path,
                                             const std::vector<RuntimePsoVariantRecord>& records,
                                             DWORD* out_last_err = nullptr) noexcept {
    RuntimePsoVariantHeader hdr{};
    hdr.count = static_cast<uint32_t>(records.size());
    std::vector<uint8_t> buf(sizeof(hdr) + records.size() * sizeof(RuntimePsoVariantRecord));
    std::memcpy(buf.data(), &hdr, sizeof(hdr));
    if (!records.empty()) {
        std::memcpy(buf.data() + sizeof(hdr), records.data(),
                    records.size() * sizeof(RuntimePsoVariantRecord));
    }
    return atomic_write_file_w(path, buf.data(), buf.size(), out_last_err);
}

inline void append_file_stamp_stat(std::ostringstream& os,
                                   const char* label,
                                   const std::filesystem::path& p) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(p, ec);
    if (!exists || ec) {
        os << label << "=missing\n";
        return;
    }
    const auto sz = std::filesystem::file_size(p, ec);
    const uint64_t sz_val = ec ? 0ULL : static_cast<uint64_t>(sz);
    ec.clear();
    const auto wt = std::filesystem::last_write_time(p, ec);
    const long long wt_val = ec ? 0LL : static_cast<long long>(wt.time_since_epoch().count());
    os << label << "=" << sz_val << ":" << wt_val << "\n";
}

inline std::string compute_pipeline_library_stamp(const std::filesystem::path& manifest_path,
                                                  const std::filesystem::path& runtime_variants_path,
                                                  const std::filesystem::path& lib_path,
                                                  const char* abi_vs_hex,
                                                  const char* abi_ms_hex = nullptr,
                                                  const char* abi_cs_hex = nullptr) {
    const char* vs_h = abi_vs_hex ? abi_vs_hex : "00000000";
    const char* ms_h = abi_ms_hex ? abi_ms_hex : vs_h;
    const char* cs_h = abi_cs_hex ? abi_cs_hex : vs_h;
    std::ostringstream os;
    os << "v=3\n";
    os << "abi_vs=" << vs_h << "\n";
    os << "abi_ms=" << ms_h << "\n";
    os << "abi_cs=" << cs_h << "\n";
    append_file_stamp_stat(os, "manifest", manifest_path);
    append_file_stamp_stat(os, "variants", runtime_variants_path);
    append_file_stamp_stat(os, "library", lib_path);
    return os.str();
}

inline std::string normalize_stamp_key(const std::string& raw_stamp) {
    std::ostringstream os;
    std::istringstream is(raw_stamp);
    std::string line;
    while (std::getline(is, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (line.find('=') != std::string::npos) {
            os << line << "\n";
        } else {
            break; // trailing metadata line (e.g. total_eligible)
        }
    }
    return os.str();
}

} // namespace mendoza::gpu::pso_shared

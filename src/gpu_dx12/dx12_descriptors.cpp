// ============================================================================
//  Mendoza | GTA VI — DX12 SM 6.6 Global Bindless Descriptor Heaps (Fase M2)
// ============================================================================

#include "dx12_descriptors.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_pso_shared.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace mendoza::gpu {

namespace {

uint64_t fnv1a_64(const void* data, size_t len) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(p[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

D3D12_TEXTURE_ADDRESS_MODE sanitize_addr_mode(D3D12_TEXTURE_ADDRESS_MODE m) {
    const uint32_t u = static_cast<uint32_t>(m);
    if (u >= static_cast<uint32_t>(D3D12_TEXTURE_ADDRESS_MODE_WRAP) &&
        u <= static_cast<uint32_t>(D3D12_TEXTURE_ADDRESS_MODE_MIRROR_ONCE)) {
        return m;
    }
    return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
}

D3D12_COMPARISON_FUNC sanitize_comp_func(D3D12_COMPARISON_FUNC f) {
    const uint32_t u = static_cast<uint32_t>(f);
    if (u >= static_cast<uint32_t>(D3D12_COMPARISON_FUNC_NEVER) &&
        u <= static_cast<uint32_t>(D3D12_COMPARISON_FUNC_ALWAYS)) {
        return f;
    }
    return D3D12_COMPARISON_FUNC_NEVER;
}

D3D12_FILTER sanitize_filter(D3D12_FILTER f) {
    switch (f) {
        case D3D12_FILTER_MIN_MAG_MIP_POINT:
        case D3D12_FILTER_MIN_MAG_POINT_MIP_LINEAR:
        case D3D12_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT:
        case D3D12_FILTER_MIN_POINT_MAG_MIP_LINEAR:
        case D3D12_FILTER_MIN_LINEAR_MAG_MIP_POINT:
        case D3D12_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
        case D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT:
        case D3D12_FILTER_MIN_MAG_MIP_LINEAR:
        case D3D12_FILTER_ANISOTROPIC:
        case D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_MAG_POINT_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_MIN_POINT_MAG_LINEAR_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_ANISOTROPIC:
            return f;
        default:
            return D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    }
}

bool is_comparison_filter(D3D12_FILTER f) {
    switch (f) {
        case D3D12_FILTER_COMPARISON_MIN_MAG_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_MAG_POINT_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_MIN_POINT_MAG_LINEAR_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_POINT_MAG_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_MIN_LINEAR_MAG_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_LINEAR_MAG_POINT_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT:
        case D3D12_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR:
        case D3D12_FILTER_COMPARISON_ANISOTROPIC:
            return true;
        default:
            return false;
    }
}

D3D12_SAMPLER_DESC sanitize_sampler_desc(const D3D12_SAMPLER_DESC* guest_desc) {
    D3D12_SAMPLER_DESC s{};
    s.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    s.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    s.MipLODBias = 0.0f;
    s.MaxAnisotropy = 1u;
    s.ComparisonFunc = D3D12_COMPARISON_FUNC_NONE;
    s.MinLOD = 0.0f;
    s.MaxLOD = D3D12_FLOAT32_MAX;

    if (!guest_desc) return s;

    s.Filter = sanitize_filter(guest_desc->Filter);
    s.AddressU = sanitize_addr_mode(guest_desc->AddressU);
    s.AddressV = sanitize_addr_mode(guest_desc->AddressV);
    s.AddressW = sanitize_addr_mode(guest_desc->AddressW);
    s.MipLODBias = std::isfinite(guest_desc->MipLODBias)
        ? std::clamp(guest_desc->MipLODBias, -16.0f, 15.99f)
        : 0.0f;
    s.MaxAnisotropy = std::clamp(guest_desc->MaxAnisotropy, 1u, 16u);
    s.ComparisonFunc = is_comparison_filter(s.Filter)
        ? sanitize_comp_func(guest_desc->ComparisonFunc)
        : D3D12_COMPARISON_FUNC_NONE;
    for (int i = 0; i < 4; ++i) {
        s.BorderColor[i] = std::isfinite(guest_desc->BorderColor[i]) ? guest_desc->BorderColor[i] : 0.0f;
    }
    s.MinLOD = std::isfinite(guest_desc->MinLOD) ? (std::max)(0.0f, guest_desc->MinLOD) : 0.0f;
    s.MaxLOD = std::isfinite(guest_desc->MaxLOD) ? (std::max)(s.MinLOD, guest_desc->MaxLOD) : D3D12_FLOAT32_MAX;
    return s;
}

bool is_typeless_dxgi_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS:
        case DXGI_FORMAT_R32G32B32_TYPELESS:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
        case DXGI_FORMAT_R32G32_TYPELESS:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R16G16_TYPELESS:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_R8G8_TYPELESS:
        case DXGI_FORMAT_R16_TYPELESS:
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC7_TYPELESS:
            return true;
        default:
            return false;
    }
}

bool is_depth_only_or_ds_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_D16_UNORM:
            return true;
        default:
            return false;
    }
}

bool is_stencil_view_format(DXGI_FORMAT f) {
    return f == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT ||
           f == DXGI_FORMAT_X24_TYPELESS_G8_UINT;
}

bool is_uav_unsupported_format(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_UNKNOWN:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS:
        case DXGI_FORMAT_X32_TYPELESS_G8X24_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
        case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_TYPELESS:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

DXGI_FORMAT default_concrete_for_typeless(DXGI_FORMAT f) {
    switch (f) {
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        case DXGI_FORMAT_R32G32B32_TYPELESS:    return DXGI_FORMAT_R32G32B32_FLOAT;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R32G32_TYPELESS:       return DXGI_FORMAT_R32G32_FLOAT;
        case DXGI_FORMAT_R32G8X24_TYPELESS:     return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R16G16_TYPELESS:       return DXGI_FORMAT_R16G16_FLOAT;
        case DXGI_FORMAT_R32_TYPELESS:          return DXGI_FORMAT_R32_FLOAT;
        case DXGI_FORMAT_R24G8_TYPELESS:        return DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
        case DXGI_FORMAT_R8G8_TYPELESS:         return DXGI_FORMAT_R8G8_UNORM;
        case DXGI_FORMAT_R16_TYPELESS:          return DXGI_FORMAT_R16_UNORM;
        case DXGI_FORMAT_R8_TYPELESS:           return DXGI_FORMAT_R8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:     return DXGI_FORMAT_B8G8R8X8_UNORM;
        case DXGI_FORMAT_BC1_TYPELESS:          return DXGI_FORMAT_BC1_UNORM;
        case DXGI_FORMAT_BC2_TYPELESS:          return DXGI_FORMAT_BC2_UNORM;
        case DXGI_FORMAT_BC3_TYPELESS:          return DXGI_FORMAT_BC3_UNORM;
        case DXGI_FORMAT_BC4_TYPELESS:          return DXGI_FORMAT_BC4_UNORM;
        case DXGI_FORMAT_BC5_TYPELESS:          return DXGI_FORMAT_BC5_UNORM;
        case DXGI_FORMAT_BC6H_TYPELESS:         return DXGI_FORMAT_BC6H_UF16;
        case DXGI_FORMAT_BC7_TYPELESS:          return DXGI_FORMAT_BC7_UNORM;
        default:                                return f;
    }
}

bool make_srv_format_and_plane(DXGI_FORMAT res_fmt, DXGI_FORMAT view_fmt,
                               DXGI_FORMAT& out_fmt, UINT& out_plane) {
    out_plane = 0u;
    if (res_fmt == DXGI_FORMAT_UNKNOWN || is_depth_only_or_ds_format(res_fmt)) {
        // Non-typeless depth resources cannot have SRVs in D3D12
        return false;
    }
    if (res_fmt == DXGI_FORMAT_R32G8X24_TYPELESS) {
        if (view_fmt == DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) {
            out_fmt = DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
            out_plane = 1u;
        } else {
            out_fmt = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            out_plane = 0u;
        }
        return true;
    }
    if (res_fmt == DXGI_FORMAT_R24G8_TYPELESS) {
        if (view_fmt == DXGI_FORMAT_X24_TYPELESS_G8_UINT) {
            out_fmt = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
            out_plane = 1u;
        } else {
            out_fmt = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            out_plane = 0u;
        }
        return true;
    }
    if (res_fmt == DXGI_FORMAT_R8_TYPELESS && view_fmt == DXGI_FORMAT_A8_UNORM) {
        // In native D3D12, A8_UNORM is not cast-compatible with R8_TYPELESS.
        // View as R8_UNORM and let write_srv swizzle (0,0,0,R) to emulate A8_UNORM.
        out_fmt = DXGI_FORMAT_R8_UNORM;
        return true;
    }
    if (!is_typeless_dxgi_format(res_fmt)) {
        // Concrete resource format: must match exactly
        out_fmt = res_fmt;
        return true;
    }
    auto is_compatible_typeless_view = [](DXGI_FORMAT typeless, DXGI_FORMAT view) noexcept -> bool {
        switch (typeless) {
            case DXGI_FORMAT_R32G32B32A32_TYPELESS:
                return view == DXGI_FORMAT_R32G32B32A32_FLOAT ||
                       view == DXGI_FORMAT_R32G32B32A32_UINT ||
                       view == DXGI_FORMAT_R32G32B32A32_SINT;
            case DXGI_FORMAT_R32G32B32_TYPELESS:
                return view == DXGI_FORMAT_R32G32B32_FLOAT ||
                       view == DXGI_FORMAT_R32G32B32_UINT ||
                       view == DXGI_FORMAT_R32G32B32_SINT;
            case DXGI_FORMAT_R16G16B16A16_TYPELESS:
                return view == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                       view == DXGI_FORMAT_R16G16B16A16_UNORM ||
                       view == DXGI_FORMAT_R16G16B16A16_UINT ||
                       view == DXGI_FORMAT_R16G16B16A16_SNORM ||
                       view == DXGI_FORMAT_R16G16B16A16_SINT;
            case DXGI_FORMAT_R32G32_TYPELESS:
                return view == DXGI_FORMAT_R32G32_FLOAT ||
                       view == DXGI_FORMAT_R32G32_UINT ||
                       view == DXGI_FORMAT_R32G32_SINT;
            case DXGI_FORMAT_R10G10B10A2_TYPELESS:
                return view == DXGI_FORMAT_R10G10B10A2_UNORM ||
                       view == DXGI_FORMAT_R10G10B10A2_UINT;
            case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                return view == DXGI_FORMAT_R8G8B8A8_UNORM ||
                       view == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB ||
                       view == DXGI_FORMAT_R8G8B8A8_UINT ||
                       view == DXGI_FORMAT_R8G8B8A8_SNORM ||
                       view == DXGI_FORMAT_R8G8B8A8_SINT;
            case DXGI_FORMAT_R16G16_TYPELESS:
                return view == DXGI_FORMAT_R16G16_FLOAT ||
                       view == DXGI_FORMAT_R16G16_UNORM ||
                       view == DXGI_FORMAT_R16G16_UINT ||
                       view == DXGI_FORMAT_R16G16_SNORM ||
                       view == DXGI_FORMAT_R16G16_SINT;
            case DXGI_FORMAT_R32_TYPELESS:
                return view == DXGI_FORMAT_R32_FLOAT ||
                       view == DXGI_FORMAT_R32_UINT ||
                       view == DXGI_FORMAT_R32_SINT;
            case DXGI_FORMAT_R8G8_TYPELESS:
                return view == DXGI_FORMAT_R8G8_UNORM ||
                       view == DXGI_FORMAT_R8G8_UINT ||
                       view == DXGI_FORMAT_R8G8_SNORM ||
                       view == DXGI_FORMAT_R8G8_SINT;
            case DXGI_FORMAT_R16_TYPELESS:
                return view == DXGI_FORMAT_R16_FLOAT ||
                       view == DXGI_FORMAT_R16_UNORM ||
                       view == DXGI_FORMAT_R16_UINT ||
                       view == DXGI_FORMAT_R16_SNORM ||
                       view == DXGI_FORMAT_R16_SINT;
            case DXGI_FORMAT_R8_TYPELESS:
                return view == DXGI_FORMAT_R8_UNORM ||
                       view == DXGI_FORMAT_R8_UINT ||
                       view == DXGI_FORMAT_R8_SNORM ||
                       view == DXGI_FORMAT_R8_SINT;
            case DXGI_FORMAT_B8G8R8A8_TYPELESS:
                return view == DXGI_FORMAT_B8G8R8A8_UNORM ||
                       view == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
            case DXGI_FORMAT_B8G8R8X8_TYPELESS:
                return view == DXGI_FORMAT_B8G8R8X8_UNORM ||
                       view == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
            case DXGI_FORMAT_BC1_TYPELESS:
                return view == DXGI_FORMAT_BC1_UNORM || view == DXGI_FORMAT_BC1_UNORM_SRGB;
            case DXGI_FORMAT_BC2_TYPELESS:
                return view == DXGI_FORMAT_BC2_UNORM || view == DXGI_FORMAT_BC2_UNORM_SRGB;
            case DXGI_FORMAT_BC3_TYPELESS:
                return view == DXGI_FORMAT_BC3_UNORM || view == DXGI_FORMAT_BC3_UNORM_SRGB;
            case DXGI_FORMAT_BC4_TYPELESS:
                return view == DXGI_FORMAT_BC4_UNORM || view == DXGI_FORMAT_BC4_SNORM;
            case DXGI_FORMAT_BC5_TYPELESS:
                return view == DXGI_FORMAT_BC5_UNORM || view == DXGI_FORMAT_BC5_SNORM;
            case DXGI_FORMAT_BC6H_TYPELESS:
                return view == DXGI_FORMAT_BC6H_UF16 || view == DXGI_FORMAT_BC6H_SF16;
            case DXGI_FORMAT_BC7_TYPELESS:
                return view == DXGI_FORMAT_BC7_UNORM || view == DXGI_FORMAT_BC7_UNORM_SRGB;
            default:
                return false;
        }
    };
    const bool view_ok = (view_fmt != DXGI_FORMAT_UNKNOWN &&
                          !is_typeless_dxgi_format(view_fmt) &&
                          !is_depth_only_or_ds_format(view_fmt) &&
                          !is_stencil_view_format(view_fmt) &&
                          is_compatible_typeless_view(res_fmt, view_fmt));
    if (!view_ok && view_fmt != DXGI_FORMAT_UNKNOWN &&
        !is_typeless_dxgi_format(view_fmt) &&
        !is_depth_only_or_ds_format(view_fmt) &&
        !is_stencil_view_format(view_fmt)) {
        static std::atomic<uint32_t> s_mismatch_logs{0u};
        const uint32_t n = s_mismatch_logs.fetch_add(1u, std::memory_order_relaxed);
        if (n < 16u) {
            spdlog::warn("[Dx12Descriptors] Incompatible typeless view fmt={} for res_fmt={} -> fallback={}",
                         static_cast<uint32_t>(view_fmt),
                         static_cast<uint32_t>(res_fmt),
                         static_cast<uint32_t>(default_concrete_for_typeless(res_fmt)));
        }
    }
    DXGI_FORMAT chosen = view_ok ? view_fmt : default_concrete_for_typeless(res_fmt);
    if (is_typeless_dxgi_format(chosen) || is_depth_only_or_ds_format(chosen)) {
        chosen = default_concrete_for_typeless(res_fmt);
    }
    out_fmt = chosen;
    return out_fmt != DXGI_FORMAT_UNKNOWN;
}

} // namespace

Dx12DescriptorManager& Dx12DescriptorManager::instance() {
    static Dx12DescriptorManager inst;
    return inst;
}

bool Dx12DescriptorManager::create_global_heaps(ID3D12Device10* dev) {
    D3D12_DESCRIPTOR_HEAP_DESC cbv_desc{};
    cbv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    cbv_desc.NumDescriptors = kCbvSrvUavTotalSlots;
    cbv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    cbv_desc.NodeMask = 0;

    HRESULT hr = dev->CreateDescriptorHeap(&cbv_desc, IID_PPV_ARGS(&cbv_srv_uav_heap_));
    if (FAILED(hr) || !cbv_srv_uav_heap_) {
        spdlog::error("[Dx12Descriptors] CreateDescriptorHeap(CBV_SRV_UAV, {}) failed: 0x{:08X}",
                      kCbvSrvUavTotalSlots, static_cast<uint32_t>(hr));
        return false;
    }
    cbv_srv_uav_heap_->SetName(L"Mendoza_GlobalBindless_CBV_SRV_UAV_512K");
    cbv_srv_uav_inc_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    cbv_srv_uav_cpu_start_ = cbv_srv_uav_heap_->GetCPUDescriptorHandleForHeapStart();
    cbv_srv_uav_gpu_start_ = cbv_srv_uav_heap_->GetGPUDescriptorHandleForHeapStart();

    D3D12_DESCRIPTOR_HEAP_DESC samp_desc{};
    samp_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;
    samp_desc.NumDescriptors = kSamplerTotalSlots;
    samp_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    samp_desc.NodeMask = 0;

    hr = dev->CreateDescriptorHeap(&samp_desc, IID_PPV_ARGS(&sampler_heap_));
    if (FAILED(hr) || !sampler_heap_) {
        spdlog::error("[Dx12Descriptors] CreateDescriptorHeap(SAMPLER, {}) failed: 0x{:08X}",
                      kSamplerTotalSlots, static_cast<uint32_t>(hr));
        return false;
    }
    sampler_heap_->SetName(L"Mendoza_GlobalBindless_SAMPLER_2K");
    sampler_inc_ = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    sampler_cpu_start_ = sampler_heap_->GetCPUDescriptorHandleForHeapStart();
    sampler_gpu_start_ = sampler_heap_->GetGPUDescriptorHandleForHeapStart();

    // Reserve slot 0 in BOTH heaps as permanent valid null descriptors
    write_null_srv_at(dev, 0u);
    const D3D12_SAMPLER_DESC null_samp = sanitize_sampler_desc(nullptr);
    dev->CreateSampler(&null_samp, sampler_cpu(0u));
    return true;
}

bool Dx12DescriptorManager::create_global_root_signature(ID3D12Device10* dev) {
    std::string rs_err;
    const HRESULT hr = pso_shared::create_global_bindless_root_signature(dev, &global_root_sig_, &rs_err);
    if (FAILED(hr) || !global_root_sig_) {
        spdlog::error("[Dx12Descriptors] CreateRootSignature(GlobalBindless SM6.6) failed (0x{:08X}): {}",
                      static_cast<uint32_t>(hr), rs_err.empty() ? "<none>" : rs_err);
        return false;
    }
    global_root_sig_->SetName(L"Mendoza_GlobalBindless_SM66_RootSig");
    sm66_bindless_ready_ = true;
    return true;
}

bool Dx12DescriptorManager::initialize() {
    if (initialized_.load(std::memory_order_acquire)) return true;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) {
        spdlog::error("[Dx12Descriptors] Cannot initialize without a valid Dx12Context");
        return false;
    }

    if (!create_global_heaps(ctx.device) || !create_global_root_signature(ctx.device)) {
        shutdown();
        return false;
    }

    {
        std::lock_guard lk(persist_mtx_);
        persist_cursor_ = kPersistentSlotStart;
        persist_free_list_.clear();
    }
    {
        std::lock_guard lk(dyn_mtx_);
        dyn_head_ = 0u;
        dyn_used_in_flight_ = 0u;
        dyn_open_count_ = 0u;
        dyn_spans_.clear();
    }
    dyn_wrap_epoch_.store(0u, std::memory_order_release);
    dyn_frame_used_.store(0u, std::memory_order_relaxed);
    dyn_open_atomic_.store(0u, std::memory_order_relaxed);
    dyn_in_flight_atomic_.store(0u, std::memory_order_relaxed);
    dynamic_peak_used_.store(0u, std::memory_order_relaxed);
    dyn_fence_waits_.store(0u, std::memory_order_relaxed);
    dyn_wraps_.store(0u, std::memory_order_relaxed);
    {
        std::lock_guard lk(sampler_mtx_);
        sampler_cursor_ = 1u;
        sampler_cache_.clear();
        const D3D12_SAMPLER_DESC null_samp = sanitize_sampler_desc(nullptr);
        sampler_cache_[fnv1a_64(&null_samp, sizeof(null_samp))] = 0u;
    }

    initialized_.store(true, std::memory_order_release);
    spdlog::info("[Dx12Descriptors] Initialized SM 6.6+ bindless heaps: CBV_SRV_UAV={} ({} persist + {} dyn, inc={}B), SAMPLER={} (inc={}B), slot0=NULL, GlobalRootSig=READY",
                 kCbvSrvUavTotalSlots, kPersistentSlotLimit - kPersistentSlotStart,
                 kDynamicRingCount, cbv_srv_uav_inc_, kSamplerTotalSlots, sampler_inc_);
    return true;
}

void Dx12DescriptorManager::shutdown() {
    const bool was_init = initialized_.exchange(false, std::memory_order_acq_rel);

    if (global_root_sig_) {
        global_root_sig_->Release();
        global_root_sig_ = nullptr;
    }
    if (cbv_srv_uav_heap_) {
        cbv_srv_uav_heap_->Release();
        cbv_srv_uav_heap_ = nullptr;
    }
    if (sampler_heap_) {
        sampler_heap_->Release();
        sampler_heap_ = nullptr;
    }
    sm66_bindless_ready_ = false;

    {
        std::lock_guard lk(persist_mtx_);
        persist_free_list_.clear();
        persist_cursor_ = kPersistentSlotStart;
    }
    {
        std::lock_guard lk(sampler_mtx_);
        sampler_cache_.clear();
        sampler_cursor_ = 1u;
    }
    {
        std::lock_guard lk(dyn_mtx_);
        dyn_head_ = 0u;
        dyn_used_in_flight_ = 0u;
        dyn_open_count_ = 0u;
        dyn_spans_.clear();
    }
    dyn_open_atomic_.store(0u, std::memory_order_relaxed);
    dyn_in_flight_atomic_.store(0u, std::memory_order_relaxed);

    if (was_init) {
        log_stats_summary("Shutdown");
    }
}

void Dx12DescriptorManager::log_stats_summary(const char* tag) const {
    const char* label = (tag && tag[0]) ? tag : "Shutdown";
    spdlog::info("[Dx12Descriptors] {} (srv={}, uav={}, cbv={}, samplers={} [dedup={}], slot70={}, raw_fb={}, invalid_desc={}, dyn_peak={}, dyn_fence_waits={}, dyn_wraps={})",
                 label,
                 srv_created_.load(std::memory_order_relaxed),
                 uav_created_.load(std::memory_order_relaxed),
                 cbv_created_.load(std::memory_order_relaxed),
                 sampler_created_.load(std::memory_order_relaxed),
                 sampler_dedup_hits_.load(std::memory_order_relaxed),
                 slot70_created_.load(std::memory_order_relaxed),
                 raw_fallback_promoted_.load(std::memory_order_relaxed),
                 invalid_guest_desc_.load(std::memory_order_relaxed),
                 dynamic_peak_used_.load(std::memory_order_relaxed),
                 dyn_fence_waits_.load(std::memory_order_relaxed),
                 dyn_wraps_.load(std::memory_order_relaxed));
}

void Dx12DescriptorManager::recycle_completed_dynamic_locked(uint64_t completed_fence) {
    if (completed_fence == UINT64_MAX) return;
    while (!dyn_spans_.empty() && dyn_spans_.front().fence_value <= completed_fence) {
        const uint32_t c = dyn_spans_.front().count;
        dyn_used_in_flight_ = (dyn_used_in_flight_ >= c) ? (dyn_used_in_flight_ - c) : 0u;
        dyn_spans_.pop_front();
    }
    dyn_in_flight_atomic_.store(dyn_used_in_flight_, std::memory_order_relaxed);
}

void Dx12DescriptorManager::commit_dynamic_span(uint64_t fence_value) {
    if (!initialized_.load(std::memory_order_acquire)) return;
    std::lock_guard lk(dyn_mtx_);
    if (dyn_open_count_ > 0u) {
        dyn_spans_.push_back(DynInFlightSpan{dyn_open_count_, fence_value});
        dyn_open_count_ = 0u;
        dyn_open_atomic_.store(0u, std::memory_order_relaxed);
    }
}

void Dx12DescriptorManager::recycle_completed_dynamic(uint64_t completed_fence) {
    if (completed_fence == UINT64_MAX) return;
    std::lock_guard lk(dyn_mtx_);
    recycle_completed_dynamic_locked(completed_fence);
}

void Dx12DescriptorManager::begin_frame(uint64_t /*frame_id*/) {
    if (!initialized_.load(std::memory_order_acquire)) return;
    const uint32_t used = dyn_frame_used_.exchange(0u, std::memory_order_relaxed);
    uint32_t prev = dynamic_peak_used_.load(std::memory_order_relaxed);
    while (used > prev && !dynamic_peak_used_.compare_exchange_weak(prev, used, std::memory_order_relaxed)) {
    }
    recycle_completed_dynamic(Dx12CommandExecutor::instance().completed_gpu_fence());
}

void Dx12DescriptorManager::bind_global_heaps(ID3D12GraphicsCommandList* cl) const {
    if (!cl || !initialized_.load(std::memory_order_acquire)) return;
    ID3D12DescriptorHeap* heaps[2] = {cbv_srv_uav_heap_, sampler_heap_};
    cl->SetDescriptorHeaps(2, heaps);
}

uint32_t Dx12DescriptorManager::alloc_persistent_slot() {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    std::lock_guard lk(persist_mtx_);
    if (!persist_free_list_.empty()) {
        const uint32_t slot = persist_free_list_.back();
        persist_free_list_.pop_back();
        return slot;
    }
    if (persist_cursor_ < kPersistentSlotLimit) {
        return persist_cursor_++;
    }
    // Wrap gracefully into the dynamic ring rather than returning invalid indices
    return alloc_dynamic_slot();
}

void Dx12DescriptorManager::free_persistent_slot(uint32_t slot) {
    if (slot < kPersistentSlotStart || slot >= kPersistentSlotLimit) return;
    std::lock_guard lk(persist_mtx_);
    persist_free_list_.push_back(slot);
}

uint32_t Dx12DescriptorManager::alloc_dynamic_slot() {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    std::unique_lock lk(dyn_mtx_);
    if (dyn_used_in_flight_ >= kDynamicRingCount) {
        recycle_completed_dynamic_locked(Dx12CommandExecutor::instance().completed_gpu_fence());
    }
    while (dyn_used_in_flight_ >= kDynamicRingCount && !dyn_spans_.empty()) {
        const uint64_t wait_fv = dyn_spans_.front().fence_value;
        lk.unlock();
        dyn_fence_waits_.fetch_add(1u, std::memory_order_relaxed);
        const bool waited_ok = Dx12CommandExecutor::instance().wait_for_gpu_fence(wait_fv, 5000u);
        lk.lock();
        recycle_completed_dynamic_locked(Dx12CommandExecutor::instance().completed_gpu_fence());
        if (!waited_ok) return 0u;
        if (dyn_used_in_flight_ >= kDynamicRingCount && !dyn_spans_.empty() && dyn_spans_.front().fence_value == wait_fv) {
            return 0u;
        }
    }
    if (dyn_used_in_flight_ >= kDynamicRingCount) {
        static std::atomic<uint32_t> s_dyn_exhaust_warn{0};
        if (s_dyn_exhaust_warn.fetch_add(1u, std::memory_order_relaxed) == 0u) {
            spdlog::warn("[Dx12Descriptors] Dynamic ring exhausted with 0 in-flight spans (open={}) -> returning null slot 0",
                         dyn_open_count_);
        }
        return 0u;
    }
    const uint32_t slot = kDynamicRingStart + dyn_head_;
    ++dyn_head_;
    if (dyn_head_ >= kDynamicRingCount) {
        dyn_head_ = 0u;
        dyn_wraps_.fetch_add(1u, std::memory_order_relaxed);
        dyn_wrap_epoch_.fetch_add(1u, std::memory_order_release);
    }
    ++dyn_used_in_flight_;
    ++dyn_open_count_;
    dyn_open_atomic_.store(dyn_open_count_, std::memory_order_relaxed);
    dyn_in_flight_atomic_.store(dyn_used_in_flight_, std::memory_order_relaxed);
    dyn_frame_used_.fetch_add(1u, std::memory_order_relaxed);
    return slot;
}

uint32_t Dx12DescriptorManager::get_or_create_sampler(const D3D12_SAMPLER_DESC* guest_desc) {
    if (!initialized_.load(std::memory_order_acquire)) return 0u;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return 0u;

    const D3D12_SAMPLER_DESC s = sanitize_sampler_desc(guest_desc);
    const uint64_t h = fnv1a_64(&s, sizeof(s));

    std::lock_guard lk(sampler_mtx_);
    if (auto it = sampler_cache_.find(h); it != sampler_cache_.end()) {
        sampler_dedup_hits_.fetch_add(1, std::memory_order_relaxed);
        return it->second;
    }
    if (sampler_cursor_ >= kSamplerTotalSlots) {
        return 0u; // Safe fallback to default sampler at slot 0
    }
    const uint32_t slot = sampler_cursor_++;
    ctx.device->CreateSampler(&s, sampler_cpu(slot));
    sampler_cache_.emplace(h, slot);
    sampler_created_.fetch_add(1, std::memory_order_relaxed);
    return slot;
}

void Dx12DescriptorManager::write_null_srv_at(ID3D12Device10* dev, uint32_t slot) const {
    if (!dev || slot >= kCbvSrvUavTotalSlots) return;
    D3D12_SHADER_RESOURCE_VIEW_DESC null_srv{};
    null_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    null_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    null_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    null_srv.Texture2D.MipLevels = 1;
    dev->CreateShaderResourceView(nullptr, &null_srv, cbv_srv_uav_cpu(slot));
}

void Dx12DescriptorManager::write_null_uav_at(ID3D12Device10* dev, uint32_t slot) const {
    if (!dev || slot >= kCbvSrvUavTotalSlots) return;
    D3D12_UNORDERED_ACCESS_VIEW_DESC null_uav{};
    null_uav.Format = DXGI_FORMAT_R32_TYPELESS;
    null_uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    null_uav.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    null_uav.Buffer.NumElements = 1;
    dev->CreateUnorderedAccessView(nullptr, nullptr, &null_uav, cbv_srv_uav_cpu(slot));
}

void Dx12DescriptorManager::write_null_cbv_at(ID3D12Device10* dev, uint32_t slot) const {
    if (!dev || slot >= kCbvSrvUavTotalSlots) return;
    // Emitted HLSL accesses all buffers (including CBVs) via ByteAddressBuffer (RAW SRV).
    D3D12_SHADER_RESOURCE_VIEW_DESC null_raw{};
    null_raw.Format = DXGI_FORMAT_R32_TYPELESS;
    null_raw.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    null_raw.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    null_raw.Buffer.FirstElement = 0;
    null_raw.Buffer.NumElements = 1;
    null_raw.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    dev->CreateShaderResourceView(nullptr, &null_raw, cbv_srv_uav_cpu(slot));
}

void Dx12DescriptorManager::write_null_slot(uint32_t slot, bool is_uav) const {
    if (!initialized_.load(std::memory_order_acquire) || slot == 0u || slot >= kCbvSrvUavTotalSlots) return;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.device) return;
    if (is_uav) {
        write_null_uav_at(ctx.device, slot);
    } else {
        write_null_srv_at(ctx.device, slot);
    }
}

bool Dx12DescriptorManager::write_raw_buffer_srv(uint32_t slot, ID3D12Resource* native_res,
                                                 uint64_t byte_offset, uint32_t size_bytes) {
    if (slot == 0u || slot >= kCbvSrvUavTotalSlots) return false;
    if (!initialized_.load(std::memory_order_acquire)) return false;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return false;

    if (!native_res) {
        write_null_cbv_at(ctx.device, slot);
        return false;
    }

    const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
    if (rdesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
        (rdesc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) != 0 ||
        byte_offset >= rdesc.Width) {
        write_null_cbv_at(ctx.device, slot);
        return false;
    }

    // D3D12 spec (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT = 16): RAW Buffer SRVs require
    // FirstElement to be a multiple of 4 (16-byte aligned byte offset).
    const uint64_t aligned_byte_off = byte_offset & ~15ULL;
    const uint64_t align_delta      = byte_offset - aligned_byte_off;
    const uint64_t first_dword      = aligned_byte_off / 4ULL;
    const uint64_t max_dwords       = (rdesc.Width - aligned_byte_off) / 4ULL;
    if (max_dwords == 0ULL) {
        write_null_cbv_at(ctx.device, slot);
        return false;
    }

    if (align_delta != 0ULL) {
        static std::atomic<uint32_t> s_raw_srv_align_logs{0};
        if (s_raw_srv_align_logs.fetch_add(1, std::memory_order_relaxed) < 4u) {
            spdlog::info("[Dx12Desc] Aligned RAW SRV byte_offset 0x{:X} -> 0x{:X} (FirstElement={} width=0x{:X})",
                         byte_offset, aligned_byte_off, first_dword, rdesc.Width);
        }
    }

    uint64_t req_dwords = (size_bytes > 0u)
        ? ((static_cast<uint64_t>(size_bytes) + align_delta + 3ULL) / 4ULL)
        : max_dwords;
    if (req_dwords > max_dwords) req_dwords = max_dwords;
    if (req_dwords > 0x0FFFFFFFULL) req_dwords = 0x0FFFFFFFULL;

    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    s.Format = DXGI_FORMAT_R32_TYPELESS;
    s.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    s.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    s.Buffer.FirstElement = first_dword;
    s.Buffer.NumElements = static_cast<UINT>((std::max<uint64_t>)(req_dwords, 1ULL));
    s.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    ctx.device->CreateShaderResourceView(native_res, &s, cbv_srv_uav_cpu(slot));
    return true;
}

bool Dx12DescriptorManager::write_raw_buffer_uav(uint32_t slot, ID3D12Resource* native_res,
                                                 uint64_t byte_offset, uint32_t size_bytes) {
    if (slot == 0u || slot >= kCbvSrvUavTotalSlots) return false;
    if (!initialized_.load(std::memory_order_acquire)) return false;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return false;

    if (!native_res) {
        write_null_uav_at(ctx.device, slot);
        return false;
    }

    const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
    if (rdesc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
        (rdesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0 ||
        byte_offset >= rdesc.Width) {
        write_null_uav_at(ctx.device, slot);
        return false;
    }

    // D3D12 spec (D3D12_RAW_UAV_SRV_BYTE_ALIGNMENT = 16): RAW Buffer UAVs require
    // FirstElement to be a multiple of 4 (16-byte aligned byte offset); passing a
    // non-multiple triggers DXGI_ERROR_INVALID_CALL (0x887A0001) + RemoveDevice.
    const uint64_t aligned_byte_off = byte_offset & ~15ULL;
    const uint64_t align_delta      = byte_offset - aligned_byte_off;
    const uint64_t first_dword      = aligned_byte_off / 4ULL;
    const uint64_t max_dwords       = (rdesc.Width - aligned_byte_off) / 4ULL;
    if (max_dwords == 0ULL) {
        write_null_uav_at(ctx.device, slot);
        return false;
    }

    if (align_delta != 0ULL) {
        static std::atomic<uint32_t> s_raw_uav_align_logs{0};
        if (s_raw_uav_align_logs.fetch_add(1, std::memory_order_relaxed) < 4u) {
            spdlog::info("[Dx12Desc] Aligned RAW UAV byte_offset 0x{:X} -> 0x{:X} (FirstElement={} width=0x{:X})",
                         byte_offset, aligned_byte_off, first_dword, rdesc.Width);
        }
    }

    uint64_t req_dwords = (size_bytes > 0u)
        ? ((static_cast<uint64_t>(size_bytes) + align_delta + 3ULL) / 4ULL)
        : max_dwords;
    if (req_dwords > max_dwords) req_dwords = max_dwords;
    if (req_dwords > 0x0FFFFFFFULL) req_dwords = 0x0FFFFFFFULL;

    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.Format = DXGI_FORMAT_R32_TYPELESS;
    u.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    u.Buffer.FirstElement = first_dword;
    u.Buffer.NumElements = static_cast<UINT>((std::max<uint64_t>)(req_dwords, 1ULL));
    u.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    ctx.device->CreateUnorderedAccessView(native_res, nullptr, &u, cbv_srv_uav_cpu(slot));
    return true;
}

GuestDescKind Dx12DescriptorManager::write_srv(uint32_t slot, ID3D12Resource* native_res,
                                               const D3D12_SHADER_RESOURCE_VIEW_DESC* desc) {
    if (slot == 0u || slot >= kCbvSrvUavTotalSlots) return GuestDescKind::Null;
    if (!initialized_.load(std::memory_order_acquire)) return GuestDescKind::Null;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return GuestDescKind::Null;

    srv_created_.fetch_add(1, std::memory_order_relaxed);
    if (!native_res) {
        if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_BUFFER) {
            write_null_cbv_at(ctx.device, slot);
        } else {
            write_null_srv_at(ctx.device, slot);
        }
        return GuestDescKind::Null;
    }

    const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
    if (rdesc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) {
        write_null_srv_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        // Unified RAW ByteAddressBuffer SRV so HLSL mendoza_buf_load() never hits
        // structured/typed view mismatches under DX12 Debug Layer / GBV.
        uint64_t byte_off = 0;
        uint32_t byte_sz  = 0;
        if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_BUFFER) {
            const uint64_t elem_sz = (desc->Buffer.StructureByteStride > 0u)
                ? static_cast<uint64_t>(desc->Buffer.StructureByteStride) : 4ULL;
            byte_off = desc->Buffer.FirstElement * elem_sz;
            if (desc->Buffer.NumElements > 0u) {
                const uint64_t span = static_cast<uint64_t>(desc->Buffer.NumElements) * elem_sz;
                byte_sz = static_cast<uint32_t>((std::min<uint64_t>)(span, 0x3FFFFFFFULL));
            }
        }
        return write_raw_buffer_srv(slot, native_res, byte_off, byte_sz)
            ? GuestDescKind::RawBuf : GuestDescKind::Null;
    }

    if ((rdesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE1D &&
         rdesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
         rdesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE3D) ||
        rdesc.SampleDesc.Count > 1u) {
        write_null_srv_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    DXGI_FORMAT srv_fmt = DXGI_FORMAT_UNKNOWN;
    UINT srv_plane = 0u;
    if (!make_srv_format_and_plane(rdesc.Format, desc ? desc->Format : DXGI_FORMAT_UNKNOWN,
                                   srv_fmt, srv_plane)) {
        write_null_srv_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    auto is_valid_component_mapping = [](UINT m) noexcept -> bool {
        if (m == 0u || (m & ~0x1FFFu) != 0u) return false;
        for (int i = 0; i < 4; ++i) {
            const UINT c = D3D12_DECODE_SHADER_4_COMPONENT_MAPPING(i, m);
            if (c > D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1) return false;
        }
        return true;
    };

    D3D12_SHADER_RESOURCE_VIEW_DESC s{};
    const UINT caller_swz = (desc && is_valid_component_mapping(desc->Shader4ComponentMapping))
        ? desc->Shader4ComponentMapping
        : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    const bool emulate_a8_on_r8 =
        (rdesc.Format == DXGI_FORMAT_R8_TYPELESS || rdesc.Format == DXGI_FORMAT_R8_UNORM) &&
        desc && desc->Format == DXGI_FORMAT_A8_UNORM;
    if (emulate_a8_on_r8 && caller_swz == D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING) {
        s.Shader4ComponentMapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0,
            D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0);
    } else {
        s.Shader4ComponentMapping = caller_swz;
    }
    s.Format = srv_fmt;
    UINT most_detailed = 0u;
    UINT mip_levels = rdesc.MipLevels;
    FLOAT min_lod = 0.0f;
    if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D) {
        s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE1D;
        if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE1D) {
            if (desc->Texture1D.MostDetailedMip < rdesc.MipLevels) {
                most_detailed = desc->Texture1D.MostDetailedMip;
            }
            const UINT avail_mips = (rdesc.MipLevels > most_detailed) ? (rdesc.MipLevels - most_detailed) : 1u;
            if (desc->Texture1D.MipLevels != 0u && desc->Texture1D.MipLevels != static_cast<UINT>(-1)) {
                mip_levels = (std::min<UINT>)(desc->Texture1D.MipLevels, avail_mips);
            } else {
                mip_levels = avail_mips;
            }
            if (desc->Texture1D.ResourceMinLODClamp > 0.0f) {
                min_lod = desc->Texture1D.ResourceMinLODClamp;
            }
        }
        s.Texture1D.MostDetailedMip = most_detailed;
        s.Texture1D.MipLevels = (std::max<UINT>)(mip_levels, 1u);
        s.Texture1D.ResourceMinLODClamp = min_lod;
        ctx.device->CreateShaderResourceView(native_res, &s, cbv_srv_uav_cpu(slot));
        return GuestDescKind::Img1dSrv;
    }
    if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE3D) {
            if (desc->Texture3D.MostDetailedMip < rdesc.MipLevels) {
                most_detailed = desc->Texture3D.MostDetailedMip;
            }
            const UINT avail_mips = (rdesc.MipLevels > most_detailed) ? (rdesc.MipLevels - most_detailed) : 1u;
            if (desc->Texture3D.MipLevels != 0u && desc->Texture3D.MipLevels != static_cast<UINT>(-1)) {
                mip_levels = (std::min<UINT>)(desc->Texture3D.MipLevels, avail_mips);
            } else {
                mip_levels = avail_mips;
            }
            if (desc->Texture3D.ResourceMinLODClamp > 0.0f) {
                min_lod = desc->Texture3D.ResourceMinLODClamp;
            }
        }
        s.Texture3D.MostDetailedMip = most_detailed;
        s.Texture3D.MipLevels = (std::max<UINT>)(mip_levels, 1u);
        s.Texture3D.ResourceMinLODClamp = min_lod;
        ctx.device->CreateShaderResourceView(native_res, &s, cbv_srv_uav_cpu(slot));
        return GuestDescKind::Img3dSrv;
    }

    const bool want_2d_array = (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2DARRAY);
    if (want_2d_array) {
        if (desc->Texture2DArray.MostDetailedMip < rdesc.MipLevels) {
            most_detailed = desc->Texture2DArray.MostDetailedMip;
        }
        const UINT avail_mips = (rdesc.MipLevels > most_detailed) ? (rdesc.MipLevels - most_detailed) : 1u;
        if (desc->Texture2DArray.MipLevels != 0u && desc->Texture2DArray.MipLevels != static_cast<UINT>(-1)) {
            mip_levels = (std::min<UINT>)(desc->Texture2DArray.MipLevels, avail_mips);
        } else {
            mip_levels = avail_mips;
        }
        if (desc->Texture2DArray.ResourceMinLODClamp > 0.0f) {
            min_lod = desc->Texture2DArray.ResourceMinLODClamp;
        }
        UINT first_slice = (desc->Texture2DArray.FirstArraySlice < rdesc.DepthOrArraySize)
            ? desc->Texture2DArray.FirstArraySlice : 0u;
        const UINT avail_slices = (rdesc.DepthOrArraySize > first_slice)
            ? (rdesc.DepthOrArraySize - first_slice) : 1u;
        UINT array_size = (desc->Texture2DArray.ArraySize != 0u && desc->Texture2DArray.ArraySize != static_cast<UINT>(-1))
            ? (std::min<UINT>)(desc->Texture2DArray.ArraySize, avail_slices) : avail_slices;
        s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        s.Texture2DArray.MostDetailedMip = most_detailed;
        s.Texture2DArray.MipLevels = (std::max<UINT>)(mip_levels, 1u);
        s.Texture2DArray.FirstArraySlice = first_slice;
        s.Texture2DArray.ArraySize = (std::max<UINT>)(array_size, 1u);
        s.Texture2DArray.PlaneSlice = srv_plane;
        s.Texture2DArray.ResourceMinLODClamp = min_lod;
        ctx.device->CreateShaderResourceView(native_res, &s, cbv_srv_uav_cpu(slot));
        return GuestDescKind::Img2dArraySrv;
    }

    s.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    if (desc && desc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2D) {
        if (desc->Texture2D.MostDetailedMip < rdesc.MipLevels) {
            most_detailed = desc->Texture2D.MostDetailedMip;
        }
        const UINT avail_mips = (rdesc.MipLevels > most_detailed) ? (rdesc.MipLevels - most_detailed) : 1u;
        if (desc->Texture2D.MipLevels != 0u && desc->Texture2D.MipLevels != static_cast<UINT>(-1)) {
            mip_levels = (std::min<UINT>)(desc->Texture2D.MipLevels, avail_mips);
        } else {
            mip_levels = avail_mips;
        }
        if (desc->Texture2D.ResourceMinLODClamp > 0.0f) {
            min_lod = desc->Texture2D.ResourceMinLODClamp;
        }
    }
    s.Texture2D.MostDetailedMip = most_detailed;
    s.Texture2D.MipLevels = (std::max<UINT>)(mip_levels, 1u);
    s.Texture2D.PlaneSlice = srv_plane;
    s.Texture2D.ResourceMinLODClamp = min_lod;
    ctx.device->CreateShaderResourceView(native_res, &s, cbv_srv_uav_cpu(slot));
    return GuestDescKind::Srv;
}

GuestDescKind Dx12DescriptorManager::write_uav(uint32_t slot, ID3D12Resource* native_res,
                                               const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc) {
    if (slot == 0u || slot >= kCbvSrvUavTotalSlots) return GuestDescKind::Null;
    if (!initialized_.load(std::memory_order_acquire)) return GuestDescKind::Null;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return GuestDescKind::Null;

    uav_created_.fetch_add(1, std::memory_order_relaxed);
    if (!native_res) {
        write_null_uav_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    const D3D12_RESOURCE_DESC rdesc = native_res->GetDesc();
    if ((rdesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0) {
        write_null_uav_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        // Unified RAW RWByteAddressBuffer UAV matching HLSL mendoza_buf_store/atomic.
        uint64_t byte_off = 0;
        uint32_t byte_sz  = 0;
        if (desc && desc->ViewDimension == D3D12_UAV_DIMENSION_BUFFER) {
            const uint64_t elem_sz = (desc->Buffer.StructureByteStride > 0u)
                ? static_cast<uint64_t>(desc->Buffer.StructureByteStride) : 4ULL;
            byte_off = desc->Buffer.FirstElement * elem_sz;
            if (desc->Buffer.NumElements > 0u) {
                const uint64_t span = static_cast<uint64_t>(desc->Buffer.NumElements) * elem_sz;
                byte_sz = static_cast<uint32_t>((std::min<uint64_t>)(span, 0x3FFFFFFFULL));
            }
        }
        return write_raw_buffer_uav(slot, native_res, byte_off, byte_sz)
            ? GuestDescKind::Uav : GuestDescKind::Null;
    }

    if (rdesc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rdesc.SampleDesc.Count > 1u) {
        write_null_uav_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    DXGI_FORMAT uav_fmt = DXGI_FORMAT_UNKNOWN;
    UINT uav_plane = 0u;
    if (!make_srv_format_and_plane(rdesc.Format, desc ? desc->Format : DXGI_FORMAT_UNKNOWN,
                                   uav_fmt, uav_plane) ||
        uav_plane != 0u || is_uav_unsupported_format(uav_fmt)) {
        write_null_uav_at(ctx.device, slot);
        return GuestDescKind::Null;
    }

    D3D12_UNORDERED_ACCESS_VIEW_DESC u{};
    u.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    u.Format = uav_fmt;
    u.Texture2D.MipSlice = 0;
    u.Texture2D.PlaneSlice = 0;
    ctx.device->CreateUnorderedAccessView(native_res, nullptr, &u, cbv_srv_uav_cpu(slot));
    return GuestDescKind::ImgUav;
}

GuestDescKind Dx12DescriptorManager::write_cbv(uint32_t slot, ID3D12Resource* native_res,
                                               uint64_t byte_offset, uint32_t size_bytes) {
    if (slot == 0u || slot >= kCbvSrvUavTotalSlots) return GuestDescKind::Null;
    if (!initialized_.load(std::memory_order_acquire)) return GuestDescKind::Null;
    cbv_created_.fetch_add(1, std::memory_order_relaxed);
    // Expose guest CBVs as RAW ByteAddressBuffer SRVs so SM 6.6 mendoza_buf_load()
    // can fetch arbitrary DWORD offsets without CBV/SRV descriptor type mismatch.
    return write_raw_buffer_srv(slot, native_res, byte_offset, size_bytes)
        ? GuestDescKind::Cbv : GuestDescKind::Null;
}

uint32_t Dx12DescriptorManager::validate_guest_desc(const MendozaGuestDesc& desc, bool is_sampler) {
    const uint32_t limit = is_sampler ? kSamplerTotalSlots : kCbvSrvUavTotalSlots;
    if (!has_valid_guest_desc_magic(desc.magic_kind) || desc.heap_idx >= limit) {
        invalid_guest_desc_.fetch_add(1, std::memory_order_relaxed);
        return 0u;
    }
    return desc.heap_idx;
}

void Dx12DescriptorManager::record_invalid_guest_desc() {
    invalid_guest_desc_.fetch_add(1, std::memory_order_relaxed);
}

void Dx12DescriptorManager::record_slot70_created() {
    slot70_created_.fetch_add(1, std::memory_order_relaxed);
}

void Dx12DescriptorManager::record_raw_fallback_hit(bool cache_hit) {
    if (cache_hit) {
        raw_fallback_cache_hit_.fetch_add(1, std::memory_order_relaxed);
    } else {
        raw_fallback_promoted_.fetch_add(1, std::memory_order_relaxed);
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE Dx12DescriptorManager::cbv_srv_uav_cpu(uint32_t slot) const {
    const uint32_t safe = (slot < kCbvSrvUavTotalSlots) ? slot : 0u;
    return D3D12_CPU_DESCRIPTOR_HANDLE{
        cbv_srv_uav_cpu_start_.ptr + static_cast<SIZE_T>(safe) * cbv_srv_uav_inc_};
}

D3D12_GPU_DESCRIPTOR_HANDLE Dx12DescriptorManager::cbv_srv_uav_gpu(uint32_t slot) const {
    const uint32_t safe = (slot < kCbvSrvUavTotalSlots) ? slot : 0u;
    return D3D12_GPU_DESCRIPTOR_HANDLE{
        cbv_srv_uav_gpu_start_.ptr + static_cast<UINT64>(safe) * cbv_srv_uav_inc_};
}

D3D12_CPU_DESCRIPTOR_HANDLE Dx12DescriptorManager::sampler_cpu(uint32_t slot) const {
    const uint32_t safe = (slot < kSamplerTotalSlots) ? slot : 0u;
    return D3D12_CPU_DESCRIPTOR_HANDLE{
        sampler_cpu_start_.ptr + static_cast<SIZE_T>(safe) * sampler_inc_};
}

D3D12_GPU_DESCRIPTOR_HANDLE Dx12DescriptorManager::sampler_gpu(uint32_t slot) const {
    const uint32_t safe = (slot < kSamplerTotalSlots) ? slot : 0u;
    return D3D12_GPU_DESCRIPTOR_HANDLE{
        sampler_gpu_start_.ptr + static_cast<UINT64>(safe) * sampler_inc_};
}

Dx12DescriptorStats Dx12DescriptorManager::get_stats() const {
    Dx12DescriptorStats st{};
    st.cbv_srv_uav_capacity = kCbvSrvUavTotalSlots;
    st.persistent_capacity = kPersistentSlotLimit - kPersistentSlotStart;
    st.dynamic_ring_capacity = kDynamicRingCount;
    st.sampler_capacity = kSamplerTotalSlots;
    {
        std::lock_guard lk(persist_mtx_);
        st.persistent_allocated = persist_cursor_ - kPersistentSlotStart;
        st.persistent_free_count = static_cast<uint32_t>(persist_free_list_.size());
    }
    {
        std::lock_guard lk(sampler_mtx_);
        st.sampler_allocated = sampler_cursor_;
    }
    st.dynamic_peak_used = dynamic_peak_used_.load(std::memory_order_relaxed);
    st.srv_created = srv_created_.load(std::memory_order_relaxed);
    st.uav_created = uav_created_.load(std::memory_order_relaxed);
    st.cbv_created = cbv_created_.load(std::memory_order_relaxed);
    st.sampler_created = sampler_created_.load(std::memory_order_relaxed);
    st.sampler_dedup_hits = sampler_dedup_hits_.load(std::memory_order_relaxed);
    st.slot70_created = slot70_created_.load(std::memory_order_relaxed);
    st.raw_fallback_promoted = raw_fallback_promoted_.load(std::memory_order_relaxed);
    st.raw_fallback_cache_hit = raw_fallback_cache_hit_.load(std::memory_order_relaxed);
    st.invalid_guest_desc = invalid_guest_desc_.load(std::memory_order_relaxed);
    st.global_rs_ready = (global_root_sig_ != nullptr);
    st.sm66_bindless_ready = sm66_bindless_ready_;
    return st;
}

} // namespace mendoza::gpu

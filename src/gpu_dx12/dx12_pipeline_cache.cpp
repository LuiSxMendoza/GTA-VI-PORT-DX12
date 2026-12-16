// ============================================================================
//  Mendoza | GTA VI — DX12 Native PSO Creation & ID3D12PipelineLibrary1 Cache
// ============================================================================

#include "dx12_pipeline.h"

#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "shader_dxil/dxil_compiler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>

namespace mendoza::gpu {

namespace {

std::wstring make_cache_lib_key_w(const char* prefix, uint64_t a, uint64_t b) {
    wchar_t buf[112]{};
    swprintf_s(buf, L"%hs_%08X_%016llX_%016llX",
               prefix,
               mendoza::shader::current_lifter_abi_hash(),
               static_cast<unsigned long long>(a),
               static_cast<unsigned long long>(b));
    return buf;
}

D3D12_PRIMITIVE_TOPOLOGY_TYPE sanitize_cache_topo_type(uint8_t raw) {
    switch (static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(raw)) {
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT:    return D3D12_PRIMITIVE_TOPOLOGY_TYPE_POINT;
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE:     return D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE: return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        case D3D12_PRIMITIVE_TOPOLOGY_TYPE_PATCH:    return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE; // No HS/DS bound
        default:                                     return D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    }
}

void maybe_dump_dred_on_device_removed(HRESULT hr, const Dx12Context& ctx) {
    if (hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET) return;
    static std::atomic<bool> s_dred_dumped{false};
    if (!s_dred_dumped.exchange(true, std::memory_order_acq_rel)) {
        const HRESULT reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : hr;
        Dx12ContextManager::instance().dump_dred_report(reason);
        if (auto lg = spdlog::default_logger()) lg->flush();
    }
}

bool is_integer_rtv_format(DXGI_FORMAT fmt) {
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

D3D12_BLEND sanitize_color_blend_factor(D3D12_BLEND b, D3D12_BLEND fallback, bool allow_dual_src) {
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

D3D12_BLEND sanitize_alpha_blend_factor(D3D12_BLEND b, D3D12_BLEND fallback, bool allow_dual_src) {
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

D3D12_BLEND_OP sanitize_blend_op(D3D12_BLEND_OP op) {
    const uint32_t v = static_cast<uint32_t>(op);
    return (v >= 1u && v <= 5u) ? op : D3D12_BLEND_OP_ADD;
}

D3D12_BLEND_DESC make_default_opaque_blend_desc() {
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

D3D12_BLEND_DESC sanitize_blend_desc(const D3D12_BLEND_DESC* src_opt,
                                     const DXGI_FORMAT rtv_formats[8],
                                     UINT num_rtvs) {
    if (!src_opt || num_rtvs == 0u) {
        return make_default_opaque_blend_desc();
    }

    const D3D12_BLEND_DESC& src = *src_opt;
    D3D12_BLEND_DESC dst = make_default_opaque_blend_desc();
    dst.AlphaToCoverageEnable = src.AlphaToCoverageEnable ? TRUE : FALSE;
    dst.IndependentBlendEnable = src.IndependentBlendEnable ? TRUE : FALSE;

    // Dual-source blend (SRC1_*) is only legal in D3D12 with 1 RT and PS exporting SV_Target1.
    // Disable dual-source here since lifted shaders do not emit dual-source outputs.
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

    // If all active RTs have write mask 0 and no blend is enabled on a color pass, force ALL.
    if (!any_non_zero_mask && !any_blend_enabled) {
        for (UINT i = 0; i < 8u; ++i) {
            dst.RenderTarget[i].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        }
    }

    // D3D12 forbids BlendEnable=TRUE on integer RTV formats (*_UINT / *_SINT).
    bool has_int_rt = false;
    for (UINT i = 0; i < active_count; ++i) {
        if (is_integer_rtv_format(rtv_formats[i])) {
            has_int_rt = true;
            break;
        }
    }
    if (has_int_rt) {
        if (!dst.IndependentBlendEnable && dst.RenderTarget[0].BlendEnable) {
            // Promote to IndependentBlendEnable so non-integer RTs keep blending while integer RTs disable it.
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

    return dst;
}

void maybe_log_blend_enabled(uint64_t pso_key, const D3D12_BLEND_DESC& blend, UINT num_rtvs) {
    bool any_en = false;
    const UINT limit = blend.IndependentBlendEnable ? (std::min<UINT>)(num_rtvs, 8u) : 1u;
    for (UINT i = 0; i < limit; ++i) {
        if (blend.RenderTarget[i].BlendEnable) {
            any_en = true;
            break;
        }
    }
    if (!any_en) return;
    static std::atomic<uint32_t> s_blend_logs{0};
    if (s_blend_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
        const auto& rt0 = blend.RenderTarget[0];
        spdlog::info("[Dx12Blend] pso=0x{:016X} indep={} rt0(en={} src={} dst={} op={} mask=0x{:X})",
                     pso_key,
                     blend.IndependentBlendEnable ? 1 : 0,
                     rt0.BlendEnable ? 1 : 0,
                     static_cast<uint32_t>(rt0.SrcBlend),
                     static_cast<uint32_t>(rt0.DestBlend),
                     static_cast<uint32_t>(rt0.BlendOp),
                     static_cast<uint32_t>(rt0.RenderTargetWriteMask));
    }
}

bool dsv_format_has_stencil(DXGI_FORMAT fmt) {
    return fmt == DXGI_FORMAT_D24_UNORM_S8_UINT ||
           fmt == DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
}

D3D12_COMPARISON_FUNC sanitize_comparison_func(D3D12_COMPARISON_FUNC f, D3D12_COMPARISON_FUNC fallback) {
    const uint32_t v = static_cast<uint32_t>(f);
    return (v >= 1u && v <= 8u) ? f : fallback;
}

D3D12_STENCIL_OP sanitize_stencil_op(D3D12_STENCIL_OP op) {
    const uint32_t v = static_cast<uint32_t>(op);
    return (v >= 1u && v <= 8u) ? op : D3D12_STENCIL_OP_KEEP;
}

D3D12_DEPTH_STENCIL_DESC make_disabled_depth_stencil_desc() {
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

D3D12_DEPTH_STENCIL_DESC sanitize_depth_stencil_desc(const D3D12_DEPTH_STENCIL_DESC* src_opt,
                                                     DXGI_FORMAT dsv_fmt) {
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

void maybe_log_depth_stencil_enabled(uint64_t pso_key, const D3D12_DEPTH_STENCIL_DESC& ds, DXGI_FORMAT dsv_fmt) {
    if (!ds.DepthEnable && !ds.StencilEnable) return;
    static std::atomic<uint32_t> s_ds_logs{0};
    if (s_ds_logs.fetch_add(1, std::memory_order_relaxed) < 8u) {
        spdlog::info("[Dx12Depth] pso=0x{:016X} dsv_fmt={} depth(en={} write={} func={}) stencil(en={})",
                     pso_key,
                     static_cast<uint32_t>(dsv_fmt),
                     ds.DepthEnable ? 1 : 0,
                     static_cast<uint32_t>(ds.DepthWriteMask),
                     static_cast<uint32_t>(ds.DepthFunc),
                     ds.StencilEnable ? 1 : 0);
    }
}

UINT sanitize_sample_count(uint8_t raw) {
    return (raw == 1u || raw == 2u || raw == 4u || raw == 8u) ? static_cast<UINT>(raw) : 1u;
}

template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename Inner>
struct alignas(void*) PsoStreamSubobject {
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = Type;
    Inner inner{};
};

struct MeshPsoStream {
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> root_sig;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> ms;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> ps;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> blend;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> sample_mask;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> rast;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> depth_stencil;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> rtv_formats;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> dsv_format;
    PsoStreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> sample_desc;
};

} // namespace

bool Dx12PipelineManager::load_pipeline_library() {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.device) return false;

    std::lock_guard lk(lib_mtx_);
    std::error_code ec;
    const uint32_t expected_abi = mendoza::shader::current_lifter_abi_hash();
    bool abi_matches = false;
    if (!library_abi_path_.empty() && std::filesystem::exists(library_abi_path_, ec)) {
        std::ifstream aifs(library_abi_path_);
        uint32_t stored_abi = 0;
        if (aifs >> std::hex >> stored_abi) {
            abi_matches = (stored_abi == expected_abi);
        }
    }

    if (abi_matches && std::filesystem::exists(library_path_, ec)) {
        const auto sz = std::filesystem::file_size(library_path_, ec);
        if (!ec && sz > 0 && sz <= (128ULL * 1024ULL * 1024ULL)) {
            std::ifstream ifs(library_path_, std::ios::binary);
            if (ifs) {
                library_blob_.resize(static_cast<size_t>(sz));
                if (ifs.read(reinterpret_cast<char*>(library_blob_.data()),
                             static_cast<std::streamsize>(sz))) {
                    HRESULT hr = ctx.device->CreatePipelineLibrary(
                        library_blob_.data(), library_blob_.size(), IID_PPV_ARGS(&pipeline_lib_));
                    if (SUCCEEDED(hr) && pipeline_lib_) {
                        library_loaded_ = true;
                        spdlog::info("[Dx12Pipeline] Loaded ID3D12PipelineLibrary1 ({:.1f} KB, abi=0x{:08X}) from {}",
                                     static_cast<double>(sz) / 1024.0, expected_abi, library_path_.string());
                        return true;
                    }
                    spdlog::info("[Dx12Pipeline] Pipeline library cache invalidated (hr=0x{:08X}); recreating fresh library",
                                 static_cast<uint32_t>(hr));
                    library_blob_.clear();
                }
            }
        }
    } else if (std::filesystem::exists(library_path_, ec)) {
        spdlog::info("[Dx12Pipeline] Pipeline library ABI mismatch (expected=0x{:08X}); rebuilding clean cache",
                     expected_abi);
    }

    HRESULT hr = ctx.device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&pipeline_lib_));
    if (FAILED(hr) || !pipeline_lib_) {
        spdlog::warn("[Dx12Pipeline] CreatePipelineLibrary(empty) failed: 0x{:08X} (running without disk PSO cache)",
                     static_cast<uint32_t>(hr));
        pipeline_lib_ = nullptr;
        return false;
    }
    library_loaded_ = false;
    return true;
}

void Dx12PipelineManager::save_pipeline_library() {
    std::vector<uint8_t> out;
    std::filesystem::path lib_path;
    std::filesystem::path abi_path;
    uint64_t stores_snapshot = 0;
    {
        std::lock_guard lk(lib_mtx_);
        if (!pipeline_lib_ || !library_dirty_) return;

        const SIZE_T needed = pipeline_lib_->GetSerializedSize();
        if (needed == 0 || needed > (128ULL * 1024ULL * 1024ULL)) return;

        out.resize(needed);
        const HRESULT hr = pipeline_lib_->Serialize(out.data(), out.size());
        if (FAILED(hr)) {
            spdlog::warn("[Dx12Pipeline] ID3D12PipelineLibrary1::Serialize failed: 0x{:08X}",
                         static_cast<uint32_t>(hr));
            return;
        }
        library_dirty_ = false;
        dirty_stores_pending_.store(0, std::memory_order_relaxed);
        async_flush_requested_.store(false, std::memory_order_relaxed);
        lib_path = library_path_;
        abi_path = library_abi_path_;
        stores_snapshot = library_stores_.load(std::memory_order_relaxed);
    }

    std::error_code ec;
    std::filesystem::create_directories(lib_path.parent_path(), ec);
    const auto tmp = lib_path.wstring() + L".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return;
        ofs.write(reinterpret_cast<const char*>(out.data()),
                  static_cast<std::streamsize>(out.size()));
    }
    std::filesystem::rename(tmp, lib_path, ec);
    if (!ec) {
        if (!abi_path.empty()) {
            std::ofstream aofs(abi_path, std::ios::trunc);
            if (aofs) {
                char abuf[16]{};
                std::snprintf(abuf, sizeof(abuf), "%08x\n", mendoza::shader::current_lifter_abi_hash());
                aofs << abuf;
            }
        }
        spdlog::info("[Dx12Pipeline] Saved ID3D12PipelineLibrary1 ({:.1f} KB, stores={}) to {}",
                     static_cast<double>(out.size()) / 1024.0,
                     stores_snapshot,
                     lib_path.string());
    }
}

ID3D12PipelineState* Dx12PipelineManager::create_native_graphics_pso(
    const std::vector<uint8_t>& vs_dxil,
    const std::vector<uint8_t>& ps_dxil,
    const GraphicsRtSignature& rt_sig,
    const std::wstring& lib_name,
    uint8_t vs_param_count,
    const D3D12_BLEND_DESC* guest_blend,
    const D3D12_DEPTH_STENCIL_DESC* guest_ds,
    uint64_t pso_key,
    bool allow_cold_compile,
    bool* out_compiled_cold) {
    if (out_compiled_cold) *out_compiled_cold = false;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    ID3D12RootSignature* rs = Dx12DescriptorManager::instance().global_root_signature();
    if (!ctx.device || !rs || vs_dxil.empty()) return nullptr;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rs;
    desc.VS = { vs_dxil.data(), vs_dxil.size() };
    if (rt_sig.is_rectlist != 0) {
        const auto& gs_dxil = get_or_create_rectlist_gs_dxil(vs_param_count);
        if (!gs_dxil.empty()) {
            desc.GS = { gs_dxil.data(), gs_dxil.size() };
        }
    }
    if (!ps_dxil.empty() && rt_sig.num_rtvs > 0) {
        desc.PS = { ps_dxil.data(), ps_dxil.size() };
    }

    desc.NumRenderTargets = (std::min<uint8_t>)(rt_sig.num_rtvs, 8u);
    for (uint8_t i = 0; i < desc.NumRenderTargets; ++i) {
        desc.RTVFormats[i] = sanitize_rtv_format(rt_sig.rtv_formats[i]);
        if (desc.RTVFormats[i] == DXGI_FORMAT_UNKNOWN) {
            desc.RTVFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }

    desc.BlendState = sanitize_blend_desc(guest_blend, desc.RTVFormats, desc.NumRenderTargets);
    maybe_log_blend_enabled(pso_key, desc.BlendState, desc.NumRenderTargets);
    desc.SampleMask = UINT_MAX;

    D3D12_RASTERIZER_DESC rast{};
    rast.FillMode = D3D12_FILL_MODE_SOLID;
    rast.CullMode = D3D12_CULL_MODE_NONE;
    rast.DepthClipEnable = FALSE;
    desc.RasterizerState = rast;

    desc.InputLayout = { nullptr, 0 };
    desc.PrimitiveTopologyType = sanitize_cache_topo_type(rt_sig.topo_type);
    desc.DSVFormat = sanitize_dsv_format(rt_sig.dsv_format);
    desc.DepthStencilState = sanitize_depth_stencil_desc(guest_ds, desc.DSVFormat);
    maybe_log_depth_stencil_enabled(pso_key, desc.DepthStencilState, desc.DSVFormat);
    desc.SampleDesc.Count = sanitize_sample_count(rt_sig.sample_count);
    desc.SampleDesc.Quality = 0;

    ID3D12PipelineState* pso = nullptr;
    {
        std::unique_lock lk(lib_mtx_, std::defer_lock);
        const bool locked = allow_cold_compile ? (lk.lock(), true) : lk.try_lock();
        if (locked && pipeline_lib_ && !lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->LoadGraphicsPipeline(lib_name.c_str(), &desc,
                                                              IID_PPV_ARGS(&pso))) && pso) {
                library_hits_.fetch_add(1, std::memory_order_relaxed);
                return pso;
            }
        }
    }

    if (!allow_cold_compile) {
        return nullptr;
    }
    if (out_compiled_cold) *out_compiled_cold = true;
    const auto pso_t0 = std::chrono::steady_clock::now();
    const HRESULT hr = ctx.device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso));
    if (SUCCEEDED(hr) && pso) {
        const auto pso_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - pso_t0).count());
        record_pso_create_sample(static_cast<uint32_t>((std::min<uint64_t>)(pso_us, UINT32_MAX)));
    }
    if (FAILED(hr) || !pso) {
        static std::atomic<uint32_t> err_logs{0};
        if (err_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::warn("[Dx12Pipeline] CreateGraphicsPipelineState failed: 0x{:08X} (num_rtvs={}, rtv0={}, dsv={}, sc={}, topo={}, vs={}B, ps={}B)",
                         static_cast<uint32_t>(hr), desc.NumRenderTargets,
                         static_cast<uint32_t>(desc.RTVFormats[0]),
                         static_cast<uint32_t>(desc.DSVFormat),
                         desc.SampleDesc.Count,
                         static_cast<uint32_t>(desc.PrimitiveTopologyType),
                         desc.VS.BytecodeLength,
                         desc.PS.BytecodeLength);
        }
        maybe_dump_dred_on_device_removed(hr, ctx);
        return nullptr;
    }

    {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_ && !lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->StorePipeline(lib_name.c_str(), pso))) {
                library_dirty_ = true;
                library_stores_.fetch_add(1, std::memory_order_relaxed);
                dirty_stores_pending_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return pso;
}

ID3D12PipelineState* Dx12PipelineManager::create_native_mesh_pso(
    const std::vector<uint8_t>& ms_dxil,
    const std::vector<uint8_t>& ps_dxil,
    const GraphicsRtSignature& rt_sig,
    const std::wstring& lib_name,
    const D3D12_BLEND_DESC* guest_blend,
    const D3D12_DEPTH_STENCIL_DESC* guest_ds,
    uint64_t pso_key,
    bool allow_cold_compile,
    bool* out_compiled_cold) {
    if (out_compiled_cold) *out_compiled_cold = false;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    ID3D12RootSignature* rs = Dx12DescriptorManager::instance().global_root_signature();
    if (!ctx.device || !ctx.supports_mesh_shaders || !rs || ms_dxil.empty()) return nullptr;

    MeshPsoStream stream{};
    stream.root_sig.inner = rs;
    stream.ms.inner = { ms_dxil.data(), ms_dxil.size() };
    if (!ps_dxil.empty() && rt_sig.num_rtvs > 0) {
        stream.ps.inner = { ps_dxil.data(), ps_dxil.size() };
    } else {
        stream.ps.inner = { nullptr, 0 };
    }

    D3D12_RT_FORMAT_ARRAY rta{};
    rta.NumRenderTargets = (std::min<uint8_t>)(rt_sig.num_rtvs, 8u);
    for (uint8_t i = 0; i < rta.NumRenderTargets; ++i) {
        rta.RTFormats[i] = sanitize_rtv_format(rt_sig.rtv_formats[i]);
        if (rta.RTFormats[i] == DXGI_FORMAT_UNKNOWN) {
            rta.RTFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    }

    stream.blend.inner = sanitize_blend_desc(guest_blend, rta.RTFormats, rta.NumRenderTargets);
    maybe_log_blend_enabled(pso_key, stream.blend.inner, rta.NumRenderTargets);
    stream.sample_mask.inner = UINT_MAX;

    D3D12_RASTERIZER_DESC rast{};
    rast.FillMode = D3D12_FILL_MODE_SOLID;
    rast.CullMode = D3D12_CULL_MODE_NONE;
    rast.DepthClipEnable = FALSE;
    stream.rast.inner = rast;

    stream.rtv_formats.inner = rta;
    stream.dsv_format.inner = sanitize_dsv_format(rt_sig.dsv_format);
    stream.depth_stencil.inner = sanitize_depth_stencil_desc(guest_ds, stream.dsv_format.inner);
    maybe_log_depth_stencil_enabled(pso_key, stream.depth_stencil.inner, stream.dsv_format.inner);
    stream.sample_desc.inner.Count = sanitize_sample_count(rt_sig.sample_count);
    stream.sample_desc.inner.Quality = 0;

    D3D12_PIPELINE_STATE_STREAM_DESC sdesc{};
    sdesc.SizeInBytes = sizeof(stream);
    sdesc.pPipelineStateSubobjectStream = &stream;

    ID3D12PipelineState* pso = nullptr;
    {
        std::unique_lock lk(lib_mtx_, std::defer_lock);
        const bool locked = allow_cold_compile ? (lk.lock(), true) : lk.try_lock();
        if (locked && pipeline_lib_ && !lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->LoadPipeline(lib_name.c_str(), &sdesc,
                                                      IID_PPV_ARGS(&pso))) && pso) {
                library_hits_.fetch_add(1, std::memory_order_relaxed);
                return pso;
            }
        }
    }

    if (!allow_cold_compile) {
        return nullptr;
    }
    if (out_compiled_cold) *out_compiled_cold = true;
    const auto pso_t0 = std::chrono::steady_clock::now();
    const HRESULT hr = ctx.device->CreatePipelineState(&sdesc, IID_PPV_ARGS(&pso));
    if (SUCCEEDED(hr) && pso) {
        const auto pso_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - pso_t0).count());
        record_pso_create_sample(static_cast<uint32_t>((std::min<uint64_t>)(pso_us, UINT32_MAX)));
    }
    if (FAILED(hr) || !pso) {
        static std::atomic<uint32_t> err_logs{0};
        if (err_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::warn("[Dx12Pipeline] CreatePipelineState(Mesh) failed: 0x{:08X} (num_rtvs={}, rtv0={}, dsv={})",
                         static_cast<uint32_t>(hr), rta.NumRenderTargets,
                         static_cast<uint32_t>(rta.RTFormats[0]),
                         static_cast<uint32_t>(stream.dsv_format.inner));
        }
        maybe_dump_dred_on_device_removed(hr, ctx);
        return nullptr;
    }

    {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_ && !lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->StorePipeline(lib_name.c_str(), pso))) {
                library_dirty_ = true;
                library_stores_.fetch_add(1, std::memory_order_relaxed);
                dirty_stores_pending_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return pso;
}

ID3D12PipelineState* Dx12PipelineManager::create_native_compute_pso(
    const std::vector<uint8_t>& cs_dxil,
    const std::wstring& lib_name,
    bool allow_cold_compile,
    bool* out_compiled_cold) {
    if (out_compiled_cold) *out_compiled_cold = false;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    ID3D12RootSignature* rs = Dx12DescriptorManager::instance().global_root_signature();
    if (!ctx.device || !rs || cs_dxil.empty()) return nullptr;

    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = rs;
    desc.CS = { cs_dxil.data(), cs_dxil.size() };

    ID3D12PipelineState* pso = nullptr;
    {
        std::unique_lock lk(lib_mtx_, std::defer_lock);
        const bool locked = allow_cold_compile ? (lk.lock(), true) : lk.try_lock();
        if (locked && pipeline_lib_ && !lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->LoadComputePipeline(lib_name.c_str(), &desc,
                                                             IID_PPV_ARGS(&pso))) && pso) {
                library_hits_.fetch_add(1, std::memory_order_relaxed);
                return pso;
            }
        }
    }

    if (!allow_cold_compile) {
        return nullptr;
    }
    if (out_compiled_cold) *out_compiled_cold = true;
    const auto pso_t0 = std::chrono::steady_clock::now();
    const HRESULT hr = ctx.device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso));
    if (SUCCEEDED(hr) && pso) {
        const auto pso_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - pso_t0).count());
        record_pso_create_sample(static_cast<uint32_t>((std::min<uint64_t>)(pso_us, UINT32_MAX)));
    }
    if (FAILED(hr) || !pso) {
        static std::atomic<uint32_t> err_logs{0};
        if (err_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
            spdlog::warn("[Dx12Pipeline] CreateComputePipelineState failed: 0x{:08X}",
                         static_cast<uint32_t>(hr));
        }
        maybe_dump_dred_on_device_removed(hr, ctx);
        return nullptr;
    }

    {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_ && !lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->StorePipeline(lib_name.c_str(), pso))) {
                library_dirty_ = true;
                library_stores_.fetch_add(1, std::memory_order_relaxed);
                dirty_stores_pending_.fetch_add(1, std::memory_order_relaxed);
            }
        }
    }
    return pso;
}

ID3D12PipelineState* Dx12PipelineManager::get_or_create_fallback_graphics_pso(
    const GraphicsRtSignature& rt_sig) {
    const uint64_t h = rt_sig.hash();
    {
        std::lock_guard lk(pso_mtx_);
        auto it = fallback_gfx_.find(h);
        if (it != fallback_gfx_.end()) return it->second;
    }

    ID3D12PipelineState* pso = create_native_graphics_pso(
        fallback_vs_dxil_, fallback_ps_dxil_, rt_sig, make_cache_lib_key_w("FB_GFX", h, 0));
    if (!pso) return nullptr;

    std::lock_guard lk(pso_mtx_);
    auto [it, inserted] = fallback_gfx_.emplace(h, pso);
    if (!inserted) {
        pso->Release();
        return it->second;
    }
    return pso;
}

ID3D12PipelineState* Dx12PipelineManager::get_or_create_fallback_mesh_pso(
    const GraphicsRtSignature& rt_sig) {
    const uint64_t h = rt_sig.hash();
    {
        std::lock_guard lk(pso_mtx_);
        auto it = fallback_mesh_.find(h);
        if (it != fallback_mesh_.end()) return it->second;
    }

    ID3D12PipelineState* pso = create_native_mesh_pso(
        fallback_ms_dxil_, fallback_ps_dxil_, rt_sig, make_cache_lib_key_w("FB_MS", h, 0));
    if (!pso) return nullptr;

    std::lock_guard lk(pso_mtx_);
    auto [it, inserted] = fallback_mesh_.emplace(h, pso);
    if (!inserted) {
        pso->Release();
        return it->second;
    }
    return pso;
}

ID3D12PipelineState* Dx12PipelineManager::get_or_create_fallback_compute_pso() {
    {
        std::lock_guard lk(pso_mtx_);
        if (fallback_cs_) return fallback_cs_;
    }

    ID3D12PipelineState* pso = create_native_compute_pso(
        fallback_cs_dxil_, make_cache_lib_key_w("FB_CS", 1, 0));
    if (!pso) return nullptr;

    std::lock_guard lk(pso_mtx_);
    if (fallback_cs_) {
        pso->Release();
        return fallback_cs_;
    }
    fallback_cs_ = pso;
    return fallback_cs_;
}

} // namespace mendoza::gpu

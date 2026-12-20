// ============================================================================
//  Mendoza | GTA VI — DX12 Native PSO Creation & ID3D12PipelineLibrary1 Cache
// ============================================================================

#include "dx12_pipeline.h"

#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_pso_shared.h"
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



void maybe_dump_dred_on_device_removed(HRESULT hr, const Dx12Context& ctx) {
    if (hr != DXGI_ERROR_DEVICE_REMOVED && hr != DXGI_ERROR_DEVICE_RESET) return;
    static std::atomic<bool> s_dred_dumped{false};
    if (!s_dred_dumped.exchange(true, std::memory_order_acq_rel)) {
        const HRESULT reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : hr;
        Dx12ContextManager::instance().dump_dred_report(reason);
        if (auto lg = spdlog::default_logger()) lg->flush();
    }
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

using pso_shared::MeshPsoStream;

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

    constexpr uint64_t kMaxPipelineLibraryBytes = pso_shared::kMaxPipelineLibraryBytes;
    if (abi_matches && std::filesystem::exists(library_path_, ec)) {
        const auto sz = std::filesystem::file_size(library_path_, ec);
        if (!ec && sz > kMaxPipelineLibraryBytes) {
            spdlog::warn("[Dx12Pipeline] Pipeline library file exceeds 2048 MB cap ({:.1f} MB); recreating fresh library",
                         static_cast<double>(sz) / (1024.0 * 1024.0));
        }
        if (!ec && sz > 0 && sz <= kMaxPipelineLibraryBytes) {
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
    if (Dx12ContextManager::instance().device_lost_count() > 0u) return;
    std::vector<uint8_t> out;
    std::filesystem::path lib_path;
    std::filesystem::path abi_path;
    uint64_t stores_snapshot = 0;
    {
        std::lock_guard lk(lib_mtx_);
        if (!pipeline_lib_ || !library_dirty_) return;

        constexpr SIZE_T kMaxPipelineLibraryBytes = static_cast<SIZE_T>(pso_shared::kMaxPipelineLibraryBytes);
        const SIZE_T needed = pipeline_lib_->GetSerializedSize();
        if (needed == 0) return;
        if (needed > kMaxPipelineLibraryBytes) {
            spdlog::warn("[Dx12Pipeline] Skipping ID3D12PipelineLibrary1 save: serialized size {:.1f} MB exceeds 2048 MB cap",
                         static_cast<double>(needed) / (1024.0 * 1024.0));
            return;
        }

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
    const size_t saved_bytes = out.size();
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs) return;
        ofs.write(reinterpret_cast<const char*>(out.data()),
                  static_cast<std::streamsize>(saved_bytes));
    }
    out.clear();
    out.shrink_to_fit();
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
                     static_cast<double>(saved_bytes) / 1024.0,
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
    bool has_a8_rtv = false;
    for (uint8_t i = 0; i < desc.NumRenderTargets; ++i) {
        desc.RTVFormats[i] = sanitize_rtv_format(rt_sig.rtv_formats[i]);
        if (desc.RTVFormats[i] == DXGI_FORMAT_UNKNOWN) {
            desc.RTVFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
        }
        if (desc.RTVFormats[i] == DXGI_FORMAT_A8_UNORM) {
            has_a8_rtv = true;
        }
    }
    const std::wstring effective_lib_name = pso_shared::apply_a8_key_suffix(lib_name, has_a8_rtv);

    desc.BlendState = pso_shared::sanitize_blend_desc(guest_blend, desc.RTVFormats, desc.NumRenderTargets);
    maybe_log_blend_enabled(pso_key, desc.BlendState, desc.NumRenderTargets);
    desc.SampleMask = UINT_MAX;

    D3D12_RASTERIZER_DESC rast{};
    rast.FillMode = D3D12_FILL_MODE_SOLID;
    rast.CullMode = D3D12_CULL_MODE_NONE;
    rast.DepthClipEnable = FALSE;
    desc.RasterizerState = rast;

    desc.InputLayout = { nullptr, 0 };
    desc.PrimitiveTopologyType = pso_shared::sanitize_cache_topo_type(rt_sig.topo_type);
    desc.DSVFormat = sanitize_dsv_format(rt_sig.dsv_format);
    desc.DepthStencilState = pso_shared::sanitize_depth_stencil_desc(guest_ds, desc.DSVFormat);
    maybe_log_depth_stencil_enabled(pso_key, desc.DepthStencilState, desc.DSVFormat);
    desc.SampleDesc.Count = pso_shared::sanitize_sample_count(rt_sig.sample_count);
    desc.SampleDesc.Quality = 0;

    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        return nullptr;
    }

    ID3D12PipelineState* pso = nullptr;
    {
        std::unique_lock lk(lib_mtx_, std::defer_lock);
        const bool locked = allow_cold_compile ? (lk.lock(), true) : lk.try_lock();
        if (locked && pipeline_lib_ && !effective_lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->LoadGraphicsPipeline(effective_lib_name.c_str(), &desc,
                                                              IID_PPV_ARGS(&pso))) && pso) {
                library_hits_.fetch_add(1, std::memory_order_relaxed);
                return pso;
            }
            library_misses_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (!allow_cold_compile) {
        return nullptr;
    }
    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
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
        if (pipeline_lib_ && !effective_lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->StorePipeline(effective_lib_name.c_str(), pso))) {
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
    bool has_a8_rtv = false;
    for (uint8_t i = 0; i < rta.NumRenderTargets; ++i) {
        rta.RTFormats[i] = sanitize_rtv_format(rt_sig.rtv_formats[i]);
        if (rta.RTFormats[i] == DXGI_FORMAT_UNKNOWN) {
            rta.RTFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
        }
        if (rta.RTFormats[i] == DXGI_FORMAT_A8_UNORM) {
            has_a8_rtv = true;
        }
    }
    const std::wstring effective_lib_name = pso_shared::apply_a8_key_suffix(lib_name, has_a8_rtv);

    stream.blend.inner = pso_shared::sanitize_blend_desc(guest_blend, rta.RTFormats, rta.NumRenderTargets);
    maybe_log_blend_enabled(pso_key, stream.blend.inner, rta.NumRenderTargets);
    stream.sample_mask.inner = UINT_MAX;

    D3D12_RASTERIZER_DESC rast{};
    rast.FillMode = D3D12_FILL_MODE_SOLID;
    rast.CullMode = D3D12_CULL_MODE_NONE;
    rast.DepthClipEnable = FALSE;
    stream.rast.inner = rast;

    stream.rtv_formats.inner = rta;
    stream.dsv_format.inner = sanitize_dsv_format(rt_sig.dsv_format);
    stream.depth_stencil.inner = pso_shared::sanitize_depth_stencil_desc(guest_ds, stream.dsv_format.inner);
    maybe_log_depth_stencil_enabled(pso_key, stream.depth_stencil.inner, stream.dsv_format.inner);
    stream.sample_desc.inner.Count = pso_shared::sanitize_sample_count(rt_sig.sample_count);
    stream.sample_desc.inner.Quality = 0;

    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        return nullptr;
    }

    D3D12_PIPELINE_STATE_STREAM_DESC sdesc{};
    sdesc.SizeInBytes = sizeof(stream);
    sdesc.pPipelineStateSubobjectStream = &stream;

    ID3D12PipelineState* pso = nullptr;
    {
        std::unique_lock lk(lib_mtx_, std::defer_lock);
        const bool locked = allow_cold_compile ? (lk.lock(), true) : lk.try_lock();
        if (locked && pipeline_lib_ && !effective_lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->LoadPipeline(effective_lib_name.c_str(), &sdesc,
                                                      IID_PPV_ARGS(&pso))) && pso) {
                library_hits_.fetch_add(1, std::memory_order_relaxed);
                return pso;
            }
            library_misses_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (!allow_cold_compile) {
        return nullptr;
    }
    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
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
        if (pipeline_lib_ && !effective_lib_name.empty()) {
            if (SUCCEEDED(pipeline_lib_->StorePipeline(effective_lib_name.c_str(), pso))) {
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

    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        return nullptr;
    }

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
            library_misses_.fetch_add(1, std::memory_order_relaxed);
        }
    }

    if (!allow_cold_compile) {
        return nullptr;
    }
    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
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

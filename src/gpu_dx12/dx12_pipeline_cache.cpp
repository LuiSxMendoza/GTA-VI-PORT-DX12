// ============================================================================
//  Mendoza | GTA VI — DX12 Native PSO Creation & ID3D12PipelineLibrary1 Cache
// ============================================================================

#include "dx12_pipeline.h"

#include "dx12_context.h"
#include "dx12_descriptors.h"
#include "dx12_pso_shared.h"
#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/isa_cache.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>

namespace mendoza::gpu {

namespace {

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

uint64_t Dx12PipelineManager::trim_pipeline_library_working_set() noexcept {
    std::shared_lock lk(lib_mtx_);
    if (!library_map_view_ || library_map_size_ == 0) return 0ULL;
    constexpr size_t kChunkBytes = 64ULL * 1024ULL * 1024ULL;
    size_t off = 0;
    while (off < library_map_size_) {
        const size_t len = (std::min)(kChunkBytes, library_map_size_ - off);
        VirtualUnlock(const_cast<uint8_t*>(library_map_view_ + off), len);
        off += len;
    }
    return static_cast<uint64_t>(library_map_size_);
}

void Dx12PipelineManager::unmap_pipeline_library_locked() {
    if (library_map_view_) {
        UnmapViewOfFile(library_map_view_);
        library_map_view_ = nullptr;
    }
    library_map_size_ = 0;
    library_map_size_atomic_.store(0ULL, std::memory_order_relaxed);
    if (library_map_) {
        CloseHandle(library_map_);
        library_map_ = nullptr;
    }
    if (library_file_ != INVALID_HANDLE_VALUE) {
        CloseHandle(library_file_);
        library_file_ = INVALID_HANDLE_VALUE;
    }
}

bool Dx12PipelineManager::load_pipeline_library() {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.device) return false;

    std::lock_guard lk(lib_mtx_);
    std::error_code ec;
    const uint32_t expected_abi = mendoza::shader::current_lifter_abi_hash_for_profile("vs_6_6");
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
            unmap_pipeline_library_locked();
            HANDLE hFile = CreateFileW(
                library_path_.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile != INVALID_HANDLE_VALUE) {
                HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
                if (hMap) {
                    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
                    if (view) {
                        library_file_ = hFile;
                        library_map_ = hMap;
                        library_map_view_ = static_cast<const uint8_t*>(view);
                        library_map_size_ = static_cast<size_t>(sz);
                        library_map_size_atomic_.store(static_cast<uint64_t>(sz), std::memory_order_relaxed);
                        HRESULT hr = ctx.device->CreatePipelineLibrary(
                            library_map_view_, library_map_size_, IID_PPV_ARGS(&pipeline_lib_));
                        if (SUCCEEDED(hr) && pipeline_lib_) {
                            library_loaded_ = true;
                            spdlog::info("[Dx12Pipeline] Loaded ID3D12PipelineLibrary1 ({:.1f} KB, abi=0x{:08X}, mapped-ro) from {}",
                                         static_cast<double>(sz) / 1024.0, expected_abi, library_path_.string());
                            return true;
                        }
                        spdlog::info("[Dx12Pipeline] Pipeline library cache invalidated (hr=0x{:08X}); recreating fresh library",
                                     static_cast<uint32_t>(hr));
                        unmap_pipeline_library_locked();
                    } else {
                        CloseHandle(hMap);
                        CloseHandle(hFile);
                    }
                } else {
                    CloseHandle(hFile);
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

void Dx12PipelineManager::save_runtime_variants_if_dirty() {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.debug_layer_enabled || Dx12ContextManager::instance().device_lost_count() > 0u) return;
    if (runtime_variants_path_.empty()) return;

    std::vector<pso_shared::RuntimePsoVariantRecord> snap;
    std::filesystem::path out_path;
    {
        std::lock_guard lk(runtime_variants_mtx_);
        if (!runtime_variants_dirty_) return;
        snap = runtime_variants_;
        out_path = runtime_variants_path_;
        runtime_variants_dirty_ = false;
    }

    DWORD err = ERROR_SUCCESS;
    if (pso_shared::save_runtime_pso_variants_atomic(out_path, snap, &err)) {
        spdlog::info("[Dx12Pipeline] Saved {} runtime PSO variants to {}",
                     snap.size(), out_path.string());
    } else {
        std::lock_guard lk(runtime_variants_mtx_);
        runtime_variants_dirty_ = true;
        spdlog::warn("[Dx12Pipeline] Atomic save of {} failed (GetLastError={})",
                     out_path.string(), err);
    }
}

void Dx12PipelineManager::record_runtime_pso_variant(
    uint64_t pso_key,
    bool is_mesh,
    const GraphicsRtSignature& rt_sig,
    const D3D12_BLEND_DESC* guest_blend,
    const D3D12_DEPTH_STENCIL_DESC* guest_ds,
    uint64_t vs_hash,
    uint64_t ms_hash,
    uint64_t ps_hash,
    uint64_t cs_hash) {
    if (pso_key == 0u) return;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.debug_layer_enabled) return;
    if (!pso_shared::is_valid_rt_sig_hint(rt_sig.num_rtvs, rt_sig.topo_type,
                                          rt_sig.rtv_formats, rt_sig.dsv_format)) {
        return;
    }

    pso_shared::RuntimePsoVariantRecord rec{};
    rec.pso_key      = pso_key;
    rec.sig_hash     = rt_sig.hash();
    rec.num_rtvs     = (std::min<uint8_t>)(rt_sig.num_rtvs, 8u);
    rec.topo_type    = rt_sig.topo_type;
    rec.sample_count = rt_sig.sample_count > 0u ? rt_sig.sample_count : 1u;
    rec.is_rectlist  = rt_sig.is_rectlist;
    if (is_mesh) rec.flags |= pso_shared::kRuntimeVariantFlagMesh;
    if (rt_sig.is_rectlist != 0u) rec.flags |= pso_shared::kRuntimeVariantFlagRect;
    for (uint8_t i = 0u; i < 8u; ++i) {
        rec.rtv_formats[i] = static_cast<uint32_t>(rt_sig.rtv_formats[i]);
    }
    rec.dsv_format = static_cast<uint32_t>(rt_sig.dsv_format);
    if (guest_blend) {
        rec.flags |= pso_shared::kRuntimeVariantFlagBlend;
        rec.blend_desc = *guest_blend;
        rec.blend_hash = pso_shared::hash_blend_desc(*guest_blend);
    }
    if (guest_ds) {
        rec.flags |= pso_shared::kRuntimeVariantFlagDs;
        rec.ds_desc = *guest_ds;
        rec.ds_hash = pso_shared::hash_ds_desc(*guest_ds);
    }

    const uint64_t dedup_key = pso_shared::runtime_variant_dedup_key(rec);
    bool added = false;
    {
        std::lock_guard lk(runtime_variants_mtx_);
        if (runtime_variant_keys_.insert(dedup_key).second) {
            if (runtime_variants_.size() < 65536u) {
                runtime_variants_.push_back(rec);
                runtime_variants_dirty_ = true;
                added = true;
            }
        }
    }
    if (!added) return;

    // Also persist rt_sig into isa_cache/pso_manifest.bin when we know the stage hashes.
    auto& isa_cache = mendoza::shader::IsaCache::instance();
    if (isa_cache.is_initialized() && (vs_hash != 0u || ms_hash != 0u || cs_hash != 0u)) {
        mendoza::shader::IsaPsoManifestEntry me{};
        me.pso_key = pso_key;
        me.vs_hash = vs_hash;
        me.ms_hash = ms_hash;
        me.ps_hash = ps_hash;
        me.cs_hash = cs_hash;
        if (is_mesh) me.flags |= mendoza::shader::kIsaPsoFlagMesh;
        me.flags |= mendoza::shader::kIsaPsoFlagHasRtSig;
        if (rt_sig.is_rectlist != 0u) me.flags |= mendoza::shader::kIsaPsoFlagRectlistVs;
        me.num_rtvs     = rec.num_rtvs;
        me.topo_type    = rec.topo_type;
        me.sample_count = rec.sample_count;
        me.is_rectlist  = rec.is_rectlist;
        for (uint8_t i = 0u; i < 8u; ++i) {
            me.rtv_formats[i] = rec.rtv_formats[i];
        }
        me.dsv_format = rec.dsv_format;
        if (guest_blend && sizeof(D3D12_BLEND_DESC) <= sizeof(me.blend_bytes)) {
            me.flags         |= mendoza::shader::kIsaPsoFlagHasBlend;
            me.blend_hash     = rec.blend_hash;
            me.blend_bytes_sz = static_cast<uint32_t>(sizeof(D3D12_BLEND_DESC));
            std::memcpy(me.blend_bytes, guest_blend, sizeof(D3D12_BLEND_DESC));
        }
        if (guest_ds && sizeof(D3D12_DEPTH_STENCIL_DESC) <= sizeof(me.ds_bytes)) {
            me.flags      |= mendoza::shader::kIsaPsoFlagHasDs;
            me.ds_hash     = rec.ds_hash;
            me.ds_bytes_sz = static_cast<uint32_t>(sizeof(D3D12_DEPTH_STENCIL_DESC));
            std::memcpy(me.ds_bytes, guest_ds, sizeof(D3D12_DEPTH_STENCIL_DESC));
        }
        isa_cache.persist_pso_entry(me);
    }
}

void Dx12PipelineManager::save_pipeline_library() {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (ctx.debug_layer_enabled || Dx12ContextManager::instance().device_lost_count() > 0u) {
        return;
    }

    save_runtime_variants_if_dirty();

    std::vector<uint8_t> out;
    std::filesystem::path lib_path;
    std::filesystem::path abi_path;
    std::filesystem::path stamp_path;
    std::filesystem::path manifest_path;
    std::filesystem::path variants_path;
    uint64_t stores_snapshot = 0;
    bool released_for_replace = false;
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

        const auto ser_t0 = std::chrono::steady_clock::now();
        out.resize(needed);
        const HRESULT hr = pipeline_lib_->Serialize(out.data(), out.size());
        const auto ser_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - ser_t0).count();
        if (FAILED(hr)) {
            spdlog::warn("[Dx12Pipeline] ID3D12PipelineLibrary1::Serialize failed: 0x{:08X} ({} ms)",
                         static_cast<uint32_t>(hr), ser_ms);
            return;
        }
        spdlog::info("[Dx12Pipeline] Serialized ID3D12PipelineLibrary1 ({:.1f} MB) in {} ms",
                     static_cast<double>(needed) / (1024.0 * 1024.0), ser_ms);
        library_dirty_ = false;
        dirty_stores_pending_.store(0, std::memory_order_relaxed);
        async_flush_requested_.store(false, std::memory_order_relaxed);
        lib_path      = library_path_;
        abi_path      = library_abi_path_;
        stamp_path    = library_stamp_path_;
        manifest_path = manifest_path_;
        variants_path = runtime_variants_path_;
        stores_snapshot = library_stores_.load(std::memory_order_relaxed);
        if (library_map_view_) {
            // Release mapped view and library object before MoveFileExW replaces lib_path on Windows.
            pipeline_lib_->Release();
            pipeline_lib_ = nullptr;
            unmap_pipeline_library_locked();
            released_for_replace = true;
        }
    }

    const size_t saved_bytes = out.size();
    DWORD write_err = ERROR_SUCCESS;
    const auto wr_t0 = std::chrono::steady_clock::now();
    const bool lib_saved = pso_shared::atomic_write_file_w(lib_path, out.data(), saved_bytes, &write_err);
    const auto wr_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - wr_t0).count();
    spdlog::info("[Dx12Pipeline] Atomic write ID3D12PipelineLibrary1 ({:.1f} MB, ok={}, err={}) in {} ms",
                 static_cast<double>(saved_bytes) / (1024.0 * 1024.0), lib_saved ? 1 : 0, write_err, wr_ms);
    out.clear();
    out.shrink_to_fit();
    if (released_for_replace && !fast_exit_after_shutdown_.load(std::memory_order_acquire) && ctx.device) {
        std::lock_guard lk(lib_mtx_);
        if (!pipeline_lib_) {
            HANDLE hFile = CreateFileW(
                lib_path.c_str(), GENERIC_READ,
                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (hFile != INVALID_HANDLE_VALUE) {
                HANDLE hMap = CreateFileMappingW(hFile, nullptr, PAGE_READONLY, 0, 0, nullptr);
                if (hMap) {
                    const void* view = MapViewOfFile(hMap, FILE_MAP_READ, 0, 0, 0);
                    if (view) {
                        library_file_ = hFile;
                        library_map_ = hMap;
                        library_map_view_ = static_cast<const uint8_t*>(view);
                        library_map_size_ = saved_bytes;
                        library_map_size_atomic_.store(static_cast<uint64_t>(saved_bytes), std::memory_order_relaxed);
                        if (FAILED(ctx.device->CreatePipelineLibrary(
                                library_map_view_, library_map_size_, IID_PPV_ARGS(&pipeline_lib_)))) {
                            pipeline_lib_ = nullptr;
                            unmap_pipeline_library_locked();
                        }
                    } else {
                        CloseHandle(hMap);
                        CloseHandle(hFile);
                    }
                } else {
                    CloseHandle(hFile);
                }
            }
            if (!pipeline_lib_) {
                if (FAILED(ctx.device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&pipeline_lib_)))) {
                    pipeline_lib_ = nullptr;
                }
            }
        }
    }
    if (lib_saved) {
        char abuf[16]{};
        char abuf_ms[16]{};
        char abuf_cs[16]{};
        const int alen    = std::snprintf(abuf,    sizeof(abuf),    "%08x", mendoza::shader::current_lifter_abi_hash_for_profile("vs_6_6"));
        const int alen_ms = std::snprintf(abuf_ms, sizeof(abuf_ms), "%08x", mendoza::shader::current_lifter_abi_hash_for_profile("ms_6_6"));
        const int alen_cs = std::snprintf(abuf_cs, sizeof(abuf_cs), "%08x", mendoza::shader::current_lifter_abi_hash_for_profile("cs_6_6"));
        (void)alen_ms; (void)alen_cs;
        if (!abi_path.empty() && alen > 0) {
            char abuf_nl[18]{};
            const int alen_nl = std::snprintf(abuf_nl, sizeof(abuf_nl), "%s\n", abuf);
            DWORD abi_err = ERROR_SUCCESS;
            if (alen_nl > 0 && !pso_shared::atomic_write_file_w(abi_path, abuf_nl, static_cast<size_t>(alen_nl), &abi_err)) {
                spdlog::warn("[Dx12Pipeline] Atomic write of {} failed (GetLastError={})",
                             abi_path.string(), abi_err);
            }
        }
        if (!stamp_path.empty()) {
            uint64_t prev_eligible = 0;
            std::error_code sec;
            if (std::filesystem::exists(stamp_path, sec) && !sec) {
                std::ifstream sifs(stamp_path);
                std::string line;
                while (std::getline(sifs, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty() && line.find('=') == std::string::npos) {
                        prev_eligible = std::strtoull(line.c_str(), nullptr, 10);
                    }
                }
            }
            const uint64_t eligible_out = prev_eligible > 0u ? prev_eligible : (stores_snapshot > 0u ? stores_snapshot : 1u);
            const std::string stamp_txt =
                pso_shared::compute_pipeline_library_stamp(manifest_path, variants_path, lib_path, abuf, abuf_ms, abuf_cs) +
                std::to_string(eligible_out) + "\n";
            DWORD stamp_err = ERROR_SUCCESS;
            if (!pso_shared::atomic_write_file_w(stamp_path, stamp_txt.data(), stamp_txt.size(), &stamp_err)) {
                spdlog::warn("[Dx12Pipeline] Atomic write of {} failed (GetLastError={})",
                             stamp_path.string(), stamp_err);
            }
        }
        spdlog::info("[Dx12Pipeline] Saved ID3D12PipelineLibrary1 ({:.1f} KB, stores={}) to {}",
                     static_cast<double>(saved_bytes) / 1024.0,
                     stores_snapshot,
                     lib_path.string());
    } else {
        spdlog::warn("[Dx12Pipeline] Atomic save of ID3D12PipelineLibrary1 to {} failed (GetLastError={})",
                     lib_path.string(), write_err);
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
    bool* out_compiled_cold,
    bool allow_store) {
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

    const std::wstring effective_lib_name = pso_shared::apply_state_key_suffix(
        pso_shared::apply_a8_key_suffix(lib_name, has_a8_rtv),
        desc.BlendState, desc.DepthStencilState);

    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        return nullptr;
    }

    ID3D12PipelineState* pso = nullptr;
    {
        std::shared_lock lk(lib_mtx_, std::defer_lock);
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

    if (allow_store && !ctx.debug_layer_enabled) {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_ && !effective_lib_name.empty()) {
            const HRESULT shr = pipeline_lib_->StorePipeline(effective_lib_name.c_str(), pso);
            if (SUCCEEDED(shr)) {
                library_dirty_ = true;
                library_stores_.fetch_add(1, std::memory_order_relaxed);
                dirty_stores_pending_.fetch_add(1, std::memory_order_relaxed);
            } else {
                static std::atomic<uint32_t> s_gfx_store_fail{0};
                if (s_gfx_store_fail.fetch_add(1, std::memory_order_relaxed) < 16u) {
                    spdlog::warn("[Dx12Pipeline] StorePipeline(Gfx) failed pso=0x{:016X} hr=0x{:08X} nrtv={} rtv0={} dsv={}",
                                 pso_key, static_cast<uint32_t>(shr), desc.NumRenderTargets,
                                 static_cast<uint32_t>(desc.RTVFormats[0]),
                                 static_cast<uint32_t>(desc.DSVFormat));
                }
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
    bool* out_compiled_cold,
    bool allow_store) {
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

    const std::wstring effective_lib_name = pso_shared::apply_state_key_suffix(
        pso_shared::apply_a8_key_suffix(lib_name, has_a8_rtv),
        stream.blend.inner, stream.depth_stencil.inner);

    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        return nullptr;
    }

    D3D12_PIPELINE_STATE_STREAM_DESC sdesc{};
    sdesc.SizeInBytes = sizeof(stream);
    sdesc.pPipelineStateSubobjectStream = &stream;

    ID3D12PipelineState* pso = nullptr;
    {
        std::shared_lock lk(lib_mtx_, std::defer_lock);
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

    if (allow_store && !ctx.debug_layer_enabled) {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_ && !effective_lib_name.empty()) {
            const HRESULT shr = pipeline_lib_->StorePipeline(effective_lib_name.c_str(), pso);
            if (SUCCEEDED(shr)) {
                library_dirty_ = true;
                library_stores_.fetch_add(1, std::memory_order_relaxed);
                dirty_stores_pending_.fetch_add(1, std::memory_order_relaxed);
            } else {
                static std::atomic<uint32_t> s_ms_store_fail{0};
                if (s_ms_store_fail.fetch_add(1, std::memory_order_relaxed) < 16u) {
                    spdlog::warn("[Dx12Pipeline] StorePipeline(Mesh) failed pso=0x{:016X} hr=0x{:08X} nrtv={} rtv0={} dsv={}",
                                 pso_key, static_cast<uint32_t>(shr), rta.NumRenderTargets,
                                 static_cast<uint32_t>(rta.RTFormats[0]),
                                 static_cast<uint32_t>(stream.dsv_format.inner));
                }
            }
        }
    }
    return pso;
}

ID3D12PipelineState* Dx12PipelineManager::create_native_compute_pso(
    const std::vector<uint8_t>& cs_dxil,
    const std::wstring& lib_name,
    bool allow_cold_compile,
    bool* out_compiled_cold,
    bool allow_store) {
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
        std::shared_lock lk(lib_mtx_, std::defer_lock);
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

    if (allow_store && !ctx.debug_layer_enabled) {
        std::lock_guard lk(lib_mtx_);
        if (pipeline_lib_ && !lib_name.empty()) {
            const HRESULT shr = pipeline_lib_->StorePipeline(lib_name.c_str(), pso);
            if (SUCCEEDED(shr)) {
                library_dirty_ = true;
                library_stores_.fetch_add(1, std::memory_order_relaxed);
                dirty_stores_pending_.fetch_add(1, std::memory_order_relaxed);
            } else {
                static std::atomic<uint32_t> s_cs_store_fail{0};
                if (s_cs_store_fail.fetch_add(1, std::memory_order_relaxed) < 16u) {
                    spdlog::warn("[Dx12Pipeline] StorePipeline(CS) failed hr=0x{:08X}",
                                 static_cast<uint32_t>(shr));
                }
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
        fallback_vs_dxil_, fallback_ps_dxil_, rt_sig, std::wstring{},
        0, nullptr, nullptr, 0, true, nullptr, /*allow_store=*/false);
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
        fallback_ms_dxil_, fallback_ps_dxil_, rt_sig, std::wstring{},
        nullptr, nullptr, 0, true, nullptr, /*allow_store=*/false);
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
        fallback_cs_dxil_, std::wstring{},
        true, nullptr, /*allow_store=*/false);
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

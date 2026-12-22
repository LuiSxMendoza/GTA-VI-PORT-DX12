// ============================================================================
//  Mendoza | GTA VI — Offline RDNA2 -> DXIL Shader Precompiler (Ronda 3)
//  Reads immutable RDNA2 ISA blobs from %LOCALAPPDATA%\Mendoza\GTA_VI\isa_cache
//  and precompiles missing SM 6.6 DXIL binaries into
//  %LOCALAPPDATA%\Mendoza\GTA_VI\shader_cache against the active per-stage ABIs.
//
//  Strict stdout protocol (flushed per line):
//    PRECOMPILE_START|<total>|<cached>|<missing>|<abi_hex>
//    PRECOMPILE_STEP|<done>|<total>|<pct>|<stage>|<hash_hex>|<elapsed_s>|<status>
//    PRECOMPILE_DONE|<ok>|<cached>|<failed>|<elapsed_s>
// ============================================================================

#include "gpu_dx12/dx12_fetch_attrs_io.h"
#include "gpu_dx12/dx12_pso_shared.h"
#include "shader_dxil/dxil_compiler.h"
#include "shader_dxil/dxil_translator.h"
#include "shader_dxil/hlsl_emitter.h"
#include "shader_dxil/isa_cache.h"
#include "shader_dxil/rdna2_cfg.h"
#include "shader_dxil/rdna2_ir.h"
#include "shader_dxil/rdna2/rdna2_decoder.h"
#include "shader_dxil/rdna2/rdna2_pso_parser.h"

#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <psapi.h>

#include <algorithm>
#include <unordered_map>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using namespace mendoza::shader;
using namespace mendoza::gpu::rdna2;
using SteadyClock = std::chrono::steady_clock;

constexpr size_t kMegaStageBytesThreshold = 4096u;
constexpr SIZE_T kWorkerStackBytes        = 8u * 1024u * 1024u;

ShaderStage to_shader_stage(IsaStageKind k) noexcept {
    switch (k) {
        case IsaStageKind::Vertex:  return ShaderStage::Vertex;
        case IsaStageKind::Pixel:   return ShaderStage::Pixel;
        case IsaStageKind::Compute: return ShaderStage::Compute;
        case IsaStageKind::Mesh:    return ShaderStage::Mesh;
        default:                    return ShaderStage::Unknown;
    }
}

const char* stage_label_upper(IsaStageKind k) noexcept {
    switch (k) {
        case IsaStageKind::Vertex:  return "VS";
        case IsaStageKind::Pixel:   return "PS";
        case IsaStageKind::Compute: return "CS";
        case IsaStageKind::Mesh:    return "MS";
        default:                    return "UNK";
    }
}

struct PrecompileSharedState {
    std::mutex              q_mtx;
    std::condition_variable q_cv;
    std::deque<IsaBlobEntry> fast_queue;
    std::deque<IsaBlobEntry> giant_queue;
    uint32_t                active_fast_workers = 0;
    bool                    no_more_fast_requeues = false;

    std::mutex              stdout_mtx;
    SteadyClock::time_point start_tp;
    uint64_t                total_count   = 0;
    uint64_t                cached_count  = 0;
    std::atomic<uint64_t>   done_count{0};
    std::atomic<uint64_t>   ok_count{0};
    std::atomic<uint64_t>   fail_count{0};
    bool                    offline_o3    = false;
    std::filesystem::path   cache_dir;
    std::filesystem::path   dump_hlsl_dir;
};

struct WorkerArg {
    PrecompileSharedState* state        = nullptr;
    bool                   is_giant_lane = false;
};

void emit_step(PrecompileSharedState& st, const IsaBlobEntry& item, const char* status) {
    const uint64_t done = st.done_count.fetch_add(1, std::memory_order_acq_rel) + 1u;
    const double pct = st.total_count > 0
        ? (100.0 * static_cast<double>(done) / static_cast<double>(st.total_count))
        : 100.0;
    const double elapsed_s = std::chrono::duration<double>(SteadyClock::now() - st.start_tp).count();
    std::lock_guard<std::mutex> lk(st.stdout_mtx);
    std::printf("PRECOMPILE_STEP|%llu|%llu|%.1f|%s|%016llX|%.2f|%s\n",
                static_cast<unsigned long long>(done),
                static_cast<unsigned long long>(st.total_count),
                pct,
                stage_label_upper(item.stage),
                static_cast<unsigned long long>(item.hash),
                elapsed_s,
                status);
    std::fflush(stdout);
}

DWORD WINAPI worker_proc(LPVOID param) {
    auto* arg = static_cast<WorkerArg*>(param);
    if (!arg || !arg->state) return 0;
    PrecompileSharedState& st = *arg->state;
    (void)arg->is_giant_lane;

    // Offline precompiler runs before the game starts: use full CPU priority on all workers.
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);

    auto& translator = DxilTranslator::instance();

    while (true) {
        IsaBlobEntry item{};
        bool got = false;
        {
            std::lock_guard<std::mutex> lk(st.q_mtx);
            // Drain light/fast shaders first so progress climbs immediately, then all
            // workers join in parallel to burn through giant shaders (RAM-guarded in DXC).
            if (!st.fast_queue.empty()) {
                item = std::move(st.fast_queue.front());
                st.fast_queue.pop_front();
                got = true;
            } else if (!st.giant_queue.empty()) {
                item = std::move(st.giant_queue.front());
                st.giant_queue.pop_front();
                got = true;
            } else {
                break;
            }
        }

        if (!got) continue;

        std::vector<uint8_t> raw;
        bool compiled_ok = false;

        if (IsaCache::load_stage_blob(item.file_path, raw) && raw.size() >= 4u) {
            XboxShaderStageInfo si{};
            si.stage          = to_shader_stage(item.stage);
            si.code_ptr       = raw.data();
            si.code_size      = raw.size();
            si.prologue_bytes = detect_xbox_shader_prologue(raw.data(), raw.size());
            if (item.stage == IsaStageKind::Vertex) {
                const auto fattr_path = mendoza::gpu::fetch_attrs_sidecar_from_blob_path(item.file_path);
                mendoza::gpu::load_fetch_attrs_sidecar(fattr_path, si.fetch_attrs);
            }

            TranslatedShader res{};
            if (!st.dump_hlsl_dir.empty()) {
                Rdna2DecodedProgram dec{};
                Rdna2Cfg cfg{};
                IrProgram ir{};
                HlslEmitResult hr{};
                if (decode_rdna2_shader(si, dec) && build_rdna2_cfg(dec, cfg) &&
                    build_rdna2_ir(dec, cfg, ir) && emit_hlsl_sm66(ir, item.hash, hr) && hr.ok) {
                    char fn[96]{};
                    std::snprintf(fn, sizeof(fn), "%s_%016llx.hlsl",
                                  isa_stage_dxc_profile(item.stage),
                                  static_cast<unsigned long long>(item.hash));
                    std::ofstream hofs(st.dump_hlsl_dir / fn, std::ios::binary | std::ios::trunc);
                    if (hofs) hofs.write(hr.hlsl_source.data(), static_cast<std::streamsize>(hr.hlsl_source.size()));
                    compiled_ok = true;
                }
            } else if (translator.translate_stage_detailed(si, res, st.offline_o3,
                                                    /*bypass_cache=*/false,
                                                    /*allow_giant_wait=*/true)) {
                compiled_ok = true;
                // If the ISA blob filename hash differs from base hash (e.g. VS with fetch_attrs),
                // also mirror the signed DXIL under item.hash so future prelaunch runs hit cache.
                if (res.hash != item.hash && !res.dxil.empty()) {
                    const char* prof = isa_stage_dxc_profile(item.stage);
                    char alias_name[96]{};
                    std::snprintf(alias_name, sizeof(alias_name), "%s_%016llx_%08x.dxil",
                                  prof,
                                  static_cast<unsigned long long>(item.hash),
                                  current_lifter_abi_hash_for_profile(prof));
                    const auto alias_path = st.cache_dir / alias_name;
                    std::error_code ec;
                    if (!std::filesystem::exists(alias_path, ec)) {
                        const auto tmp_path = alias_path.string() + ".tmp." + std::to_string(GetCurrentThreadId());
                        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
                        if (ofs) {
                            ofs.write(reinterpret_cast<const char*>(res.dxil.data()),
                                      static_cast<std::streamsize>(res.dxil.size()));
                            ofs.close();
                            std::filesystem::rename(tmp_path, alias_path, ec);
                            if (ec) std::filesystem::remove(tmp_path, ec);
                        }
                    }
                }
            }
        }

        if (compiled_ok) {
            st.ok_count.fetch_add(1, std::memory_order_relaxed);
            emit_step(st, item, "OK");
        } else {
            st.fail_count.fetch_add(1, std::memory_order_relaxed);
            emit_step(st, item, "FAIL");
        }
    }
    return 0;
}

// ============================================================================
//  R3c Bloque 1: Offline Headless DX12 Pipeline Library Baker (--bake-pso)
//  Shares 100% of RootSignature, sanitizers & library keys via dx12_pso_shared.h
// ============================================================================
using OfflineRtSignature = mendoza::gpu::pso_shared::CanonicalRtSignature;

std::filesystem::path get_exe_dir() {
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0 || len >= std::size(buf)) return std::filesystem::current_path();
    return std::filesystem::path(buf).parent_path();
}

bool read_binary_file(const std::filesystem::path& p, std::vector<uint8_t>& out) {
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const auto sz = ifs.tellg();
    if (sz <= 0) return false;
    out.resize(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    return static_cast<bool>(ifs.read(reinterpret_cast<char*>(out.data()), sz));
}

void query_proc_mem_mb(uint64_t& priv_mb, uint64_t& avail_phys_mb) {
    priv_mb = 0;
    avail_phys_mb = 16384;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        priv_mb = static_cast<uint64_t>(pmc.PrivateUsage) / (1024ULL * 1024ULL);
    }
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        avail_phys_mb = static_cast<uint64_t>(ms.ullAvailPhys) / (1024ULL * 1024ULL);
    }
}

bool create_headless_dx12_device(ID3D12SDKConfiguration1*& out_sdk_cfg,
                                 ID3D12DeviceFactory*& out_dev_factory,
                                 ID3D12Device10*& out_device,
                                 bool& out_mesh_supported,
                                 bool enable_debug_layer = false) {
    out_sdk_cfg = nullptr;
    out_dev_factory = nullptr;
    out_device = nullptr;
    out_mesh_supported = false;

    using PFN_D3D12GetInterface = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);
    HMODULE d3d12_mod = LoadLibraryA("d3d12.dll");
    std::string agility_path_used;
    if (d3d12_mod) {
        auto pGetIface = reinterpret_cast<PFN_D3D12GetInterface>(GetProcAddress(d3d12_mod, "D3D12GetInterface"));
        if (pGetIface && SUCCEEDED(pGetIface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(&out_sdk_cfg))) && out_sdk_cfg) {
            const std::string exe_dir = get_exe_dir().string();
            std::vector<std::string> cands;
            if (const char* env_p = std::getenv("MENDOZA_AGILITY_SDK_PATH"); env_p && env_p[0]) {
                cands.emplace_back(env_p);
            }
            cands.emplace_back(".\\D3D12\\");
            cands.emplace_back(exe_dir + "\\D3D12\\");
            cands.emplace_back(exe_dir + "\\D3D12");
            for (const auto& path : cands) {
                ID3D12DeviceFactory* fac = nullptr;
                if (SUCCEEDED(out_sdk_cfg->CreateDeviceFactory(618u, path.c_str(), IID_PPV_ARGS(&fac))) && fac) {
                    out_dev_factory = fac;
                    agility_path_used = path;
                    break;
                }
            }
        }
    }

    if (enable_debug_layer) {
        ID3D12Debug* dbg = nullptr;
        if (out_dev_factory && SUCCEEDED(out_dev_factory->GetConfigurationInterface(CLSID_D3D12Debug, IID_PPV_ARGS(&dbg))) && dbg) {
            dbg->EnableDebugLayer();
            std::fprintf(stderr, "[BakeDebugMS] ID3D12Debug enabled via Agility DeviceFactory (%s)\n", agility_path_used.c_str());
            dbg->Release();
        } else if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg))) && dbg) {
            dbg->EnableDebugLayer();
            std::fprintf(stderr, "[BakeDebugMS] ID3D12Debug enabled via inbox D3D12GetDebugInterface\n");
            dbg->Release();
        } else {
            std::fprintf(stderr, "[BakeDebugMS] Failed to enable ID3D12Debug\n");
        }
    }
    if (out_dev_factory) {
        spdlog::info("[mendoza_shader_precompile] Agility SDK 618 loaded from '{}'", agility_path_used);
    } else {
        spdlog::warn("[mendoza_shader_precompile] Agility SDK 618 NOT loaded; falling back to inbox D3D12");
    }

    IDXGIFactory6* dxgi_fac = nullptr;
    if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&dxgi_fac))) || !dxgi_fac) {
        return false;
    }
    IDXGIAdapter1* adapter = nullptr;
    for (UINT idx = 0; SUCCEEDED(dxgi_fac->EnumAdapterByGpuPreference(idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))); ++idx) {
        DXGI_ADAPTER_DESC1 desc{};
        adapter->GetDesc1(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) {
            adapter->Release();
            adapter = nullptr;
            continue;
        }
        HRESULT hr = E_FAIL;
        if (out_dev_factory) {
            hr = out_dev_factory->CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&out_device));
        } else {
            hr = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&out_device));
        }
        adapter->Release();
        adapter = nullptr;
        if (SUCCEEDED(hr) && out_device) {
            break;
        }
    }
    dxgi_fac->Release();
    if (!out_device) return false;

    D3D12_FEATURE_DATA_D3D12_OPTIONS7 opts7{};
    if (SUCCEEDED(out_device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &opts7, sizeof(opts7)))) {
        out_mesh_supported = (opts7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1);
    }
    return true;
}

struct BakeJob {
    IsaPsoManifestEntry entry{};
    OfflineRtSignature  rt_sig{};
    uint64_t            sig_h = 0;
    uint64_t            ds_key_h = 0;
    bool                has_blend = false;
    D3D12_BLEND_DESC    blend_desc{};
    bool                has_ds = false;
    D3D12_DEPTH_STENCIL_DESC ds_desc{};
    std::filesystem::path stage0_dxil; // CS, MS, or VS
    std::filesystem::path stage1_dxil; // PS (optional)
    std::wstring        effective_key;
    uint32_t            dxil_bytes = 0;
    uint8_t             vs_param_cnt = 0;
    uint8_t             kind = 0; // 1=CS, 2=MS, 3=GFX
};

struct PsoBakeSharedState {
    ID3D12Device10*         device = nullptr;
    ID3D12RootSignature*    root_sig = nullptr;
    ID3D12PipelineLibrary1* pipeline_lib = nullptr;
    std::filesystem::path   cache_dir;
    bool                    dxc_initialized = false;
    std::mutex              gs_mtx;
    std::unordered_map<uint8_t, std::vector<uint8_t>> rectlist_gs_cache;

    std::mutex              lib_mtx;
    std::mutex              q_mtx;
    std::condition_variable q_cv;
    std::deque<BakeJob>     jobs;
    uint32_t                giant_active = 0;
    uint32_t                mega_active  = 0;
    uint32_t                max_giants   = 4;
    uint32_t                max_megas    = 2;
    bool                    done_pushing = true;

    std::atomic<uint64_t>   baked_ok{0};
    std::atomic<uint64_t>   baked_fail{0};
    std::atomic<uint64_t>   store_invalidarg_count{0};
    std::atomic<uint64_t>   done_count{0};
    uint64_t                total_count = 0;
    SteadyClock::time_point start_tp;
    std::mutex              print_mtx;
    std::atomic<int64_t>    last_print_ms{0};
};

const std::vector<uint8_t>& get_or_compile_rectlist_gs(PsoBakeSharedState& st, uint8_t param_count) {
    const uint8_t clamped = (std::min<uint8_t>)(param_count, 16u);
    std::lock_guard lk(st.gs_mtx);
    if (auto it = st.rectlist_gs_cache.find(clamped); it != st.rectlist_gs_cache.end()) {
        return it->second;
    }
    const uint64_t gs_hash = mendoza::gpu::pso_shared::rectlist_gs_shader_hash(clamped);
    char fname[96]{};
    std::snprintf(fname, sizeof(fname), "gs_6_6_%016llx_%08x.dxil",
                  static_cast<unsigned long long>(gs_hash),
                  current_lifter_abi_hash_for_profile("gs_6_6"));
    std::vector<uint8_t> dxil;
    if (!read_binary_file(st.cache_dir / fname, dxil)) {
        if (!st.dxc_initialized) {
            DxilCompiler::instance().initialize(st.cache_dir);
            st.dxc_initialized = true;
        }
        DxilCompileRequest req{};
        req.source_name    = "rectlist_gs.hlsl";
        req.hlsl_source    = mendoza::gpu::pso_shared::build_rectlist_gs_hlsl(clamped);
        req.entry_point    = "main";
        req.target_profile = "gs_6_6";
        req.shader_hash    = gs_hash;
        req.bypass_cache   = false;
        DxilCompileResult res{};
        if (DxilCompiler::instance().compile(req, res) && res.ok) {
            dxil = std::move(res.dxil);
        }
    }
    auto [it, _] = st.rectlist_gs_cache.emplace(clamped, std::move(dxil));
    return it->second;
}

DWORD WINAPI pso_bake_worker_proc(LPVOID param) {
    auto* st = static_cast<PsoBakeSharedState*>(param);
    constexpr uint32_t kGiantBytes = 256u * 1024u;
    constexpr uint32_t kMegaBytes  = 1024u * 1024u;
    constexpr uint64_t kRamHardMb  = 15360u;
    constexpr uint64_t kRamSoftMb  = 14336u;

    for (;;) {
        uint64_t priv_mb = 0, avail_mb = 16384;
        query_proc_mem_mb(priv_mb, avail_mb);

        BakeJob job{};
        bool got_job = false;
        bool took_giant = false;
        bool took_mega = false;
        {
            std::unique_lock lk(st->q_mtx);
            while (!st->jobs.empty()) {
                const bool ram_hard = (priv_mb >= kRamHardMb) || (avail_mb < 1536u);
                const bool ram_soft = (priv_mb < kRamSoftMb) && (avail_mb >= 2048u);
                const uint32_t g_lim = ram_hard ? 1u : (ram_soft ? st->max_giants : 2u);
                const uint32_t m_lim = ram_hard ? 1u : (ram_soft ? st->max_megas : 1u);

                size_t pick = SIZE_MAX;
                for (size_t i = 0; i < st->jobs.size(); ++i) {
                    const auto& c = st->jobs[i];
                    const bool g = (c.dxil_bytes >= kGiantBytes);
                    const bool m = (c.dxil_bytes >= kMegaBytes);
                    if (!g) { pick = i; break; }
                    if (m && st->mega_active < m_lim && st->giant_active < g_lim) { pick = i; break; }
                    if (!m && st->giant_active < g_lim) { pick = i; break; }
                }
                if (pick != SIZE_MAX) {
                    job = std::move(st->jobs[pick]);
                    st->jobs.erase(st->jobs.begin() + static_cast<std::ptrdiff_t>(pick));
                    took_giant = (job.dxil_bytes >= kGiantBytes);
                    took_mega  = (job.dxil_bytes >= kMegaBytes);
                    if (took_giant) ++st->giant_active;
                    if (took_mega)  ++st->mega_active;
                    got_job = true;
                    break;
                }
                st->q_cv.wait_for(lk, std::chrono::milliseconds(50));
                lk.unlock();
                query_proc_mem_mb(priv_mb, avail_mb);
                lk.lock();
            }
        }
        if (!got_job) break;

        bool ok = false;
        std::vector<uint8_t> b0, b1;
        const bool b0_ok = read_binary_file(job.stage0_dxil, b0);
        const bool b1_ok = job.stage1_dxil.empty() ? true : read_binary_file(job.stage1_dxil, b1);

        if (b0_ok && b1_ok) {
            ID3D12PipelineState* pso = nullptr;
            HRESULT hr = E_FAIL;
            if (job.kind == 1u) {
                D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = st->root_sig;
                desc.CS = { b0.data(), b0.size() };
                hr = st->device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso));
            } else if (job.kind == 2u) {
                mendoza::gpu::pso_shared::MeshPsoStream stream{};
                stream.root_sig.inner = st->root_sig;
                stream.ms.inner = { b0.data(), b0.size() };
                D3D12_RT_FORMAT_ARRAY rta{};
                rta.NumRenderTargets = (std::min<uint8_t>)(job.rt_sig.num_rtvs, 8u);
                for (UINT i = 0; i < rta.NumRenderTargets; ++i) {
                    rta.RTFormats[i] = mendoza::gpu::pso_shared::sanitize_rtv_format(job.rt_sig.rtv_formats[i]);
                    if (rta.RTFormats[i] == DXGI_FORMAT_UNKNOWN) {
                        rta.RTFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
                    }
                }
                if (!b1.empty() && rta.NumRenderTargets > 0) stream.ps.inner = { b1.data(), b1.size() };
                stream.blend.inner = mendoza::gpu::pso_shared::sanitize_blend_desc(
                    job.has_blend ? &job.blend_desc : nullptr, rta.RTFormats, rta.NumRenderTargets);
                stream.sample_mask.inner = UINT_MAX;
                D3D12_RASTERIZER_DESC rast{};
                rast.FillMode = D3D12_FILL_MODE_SOLID;
                rast.CullMode = D3D12_CULL_MODE_NONE;
                rast.DepthClipEnable = FALSE;
                stream.rast.inner = rast;
                stream.rtv_formats.inner = rta;
                stream.dsv_format.inner = mendoza::gpu::pso_shared::sanitize_dsv_format(job.rt_sig.dsv_format);
                stream.depth_stencil.inner = mendoza::gpu::pso_shared::sanitize_depth_stencil_desc(
                    job.has_ds ? &job.ds_desc : nullptr, stream.dsv_format.inner);
                stream.sample_desc.inner.Count = mendoza::gpu::pso_shared::sanitize_sample_count(job.rt_sig.sample_count);
                stream.sample_desc.inner.Quality = 0;
                D3D12_PIPELINE_STATE_STREAM_DESC sdesc{ sizeof(stream), &stream };
                hr = st->device->CreatePipelineState(&sdesc, IID_PPV_ARGS(&pso));
            } else if (job.kind == 3u) {
                D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
                desc.pRootSignature = st->root_sig;
                desc.VS = { b0.data(), b0.size() };
                if (job.rt_sig.is_rectlist != 0u) {
                    const auto& gs = get_or_compile_rectlist_gs(*st, job.vs_param_cnt);
                    if (!gs.empty()) desc.GS = { gs.data(), gs.size() };
                }
                desc.NumRenderTargets = (std::min<uint8_t>)(job.rt_sig.num_rtvs, 8u);
                for (UINT i = 0; i < desc.NumRenderTargets; ++i) {
                    desc.RTVFormats[i] = mendoza::gpu::pso_shared::sanitize_rtv_format(job.rt_sig.rtv_formats[i]);
                    if (desc.RTVFormats[i] == DXGI_FORMAT_UNKNOWN) {
                        desc.RTVFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
                    }
                }
                if (!b1.empty() && desc.NumRenderTargets > 0) desc.PS = { b1.data(), b1.size() };
                desc.BlendState = mendoza::gpu::pso_shared::sanitize_blend_desc(
                    job.has_blend ? &job.blend_desc : nullptr, desc.RTVFormats, desc.NumRenderTargets);
                desc.SampleMask = UINT_MAX;
                D3D12_RASTERIZER_DESC rast{};
                rast.FillMode = D3D12_FILL_MODE_SOLID;
                rast.CullMode = D3D12_CULL_MODE_NONE;
                rast.DepthClipEnable = FALSE;
                desc.RasterizerState = rast;
                desc.InputLayout = { nullptr, 0 };
                desc.PrimitiveTopologyType = mendoza::gpu::pso_shared::sanitize_cache_topo_type(job.rt_sig.topo_type);
                desc.DSVFormat = mendoza::gpu::pso_shared::sanitize_dsv_format(job.rt_sig.dsv_format);
                desc.DepthStencilState = mendoza::gpu::pso_shared::sanitize_depth_stencil_desc(
                    job.has_ds ? &job.ds_desc : nullptr, desc.DSVFormat);
                desc.SampleDesc.Count = mendoza::gpu::pso_shared::sanitize_sample_count(job.rt_sig.sample_count);
                desc.SampleDesc.Quality = 0;
                hr = st->device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso));
            }
            if (SUCCEEDED(hr) && pso) {
                HRESULT shr = S_OK;
                {
                    std::lock_guard llk(st->lib_mtx);
                    shr = st->pipeline_lib->StorePipeline(job.effective_key.c_str(), pso);
                    if (SUCCEEDED(shr)) {
                        ok = true;
                    }
                }
                if (!ok) {
                    if (shr == E_INVALIDARG) {
                        st->store_invalidarg_count.fetch_add(1, std::memory_order_relaxed);
                    }
                    static std::atomic<uint32_t> s_store_fail_logs{0};
                    if (s_store_fail_logs.fetch_add(1, std::memory_order_relaxed) < 16u) {
                        spdlog::warn("[mendoza_shader_precompile] StorePipeline failed kind={} pso=0x{:016X} hr=0x{:08X} nrtv={} rtv0={} dsv={} rect={} vsp={} blend={} ds={}",
                                     static_cast<unsigned>(job.kind),
                                     static_cast<unsigned long long>(job.entry.pso_key),
                                     static_cast<unsigned>(shr),
                                     static_cast<unsigned>(job.rt_sig.num_rtvs),
                                     static_cast<unsigned>(job.rt_sig.rtv_formats[0]),
                                     static_cast<unsigned>(job.rt_sig.dsv_format),
                                     static_cast<unsigned>(job.rt_sig.is_rectlist),
                                     static_cast<unsigned>(job.vs_param_cnt),
                                     job.has_blend ? 1 : 0, job.has_ds ? 1 : 0);
                    }
                }
                // Immediate release right after StorePipeline() to keep RAM/VRAM flat.
                pso->Release();
                pso = nullptr;
            } else {
                static std::atomic<uint32_t> s_create_fail_logs{0};
                if (s_create_fail_logs.fetch_add(1, std::memory_order_relaxed) < 8) {
                    spdlog::warn("[mendoza_shader_precompile] CreatePSO failed kind={} pso=0x{:016X} hr=0x{:08X} nrtv={} rtv0={} dsv={} rect={} vsp={}",
                                 static_cast<unsigned>(job.kind),
                                 static_cast<unsigned long long>(job.entry.pso_key),
                                 static_cast<unsigned>(hr),
                                 static_cast<unsigned>(job.rt_sig.num_rtvs),
                                 static_cast<unsigned>(job.rt_sig.rtv_formats[0]),
                                 static_cast<unsigned>(job.rt_sig.dsv_format),
                                 static_cast<unsigned>(job.rt_sig.is_rectlist),
                                 static_cast<unsigned>(job.vs_param_cnt));
                }
            }
        }

        if (took_giant || took_mega) {
            std::lock_guard lk(st->q_mtx);
            if (took_giant && st->giant_active > 0) --st->giant_active;
            if (took_mega && st->mega_active > 0) --st->mega_active;
            st->q_cv.notify_all();
        }

        if (ok) st->baked_ok.fetch_add(1, std::memory_order_relaxed);
        else    st->baked_fail.fetch_add(1, std::memory_order_relaxed);
        const uint64_t done = st->done_count.fetch_add(1, std::memory_order_relaxed) + 1u;
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            SteadyClock::now() - st->start_tp).count();
        const int64_t prev_ms = st->last_print_ms.load(std::memory_order_relaxed);
        if (done == st->total_count || (now_ms - prev_ms) >= 120) {
            st->last_print_ms.store(now_ms, std::memory_order_relaxed);
            const double dt = static_cast<double>(now_ms) / 1000.0;
            const double pct = st->total_count > 0 ? (100.0 * static_cast<double>(done) / static_cast<double>(st->total_count)) : 100.0;
            const char* kstr = (job.kind == 1u) ? "CS" : ((job.kind == 2u) ? "MS" : "GFX");
            std::lock_guard plk(st->print_mtx);
            std::printf("PRECOMPILE_PSO_STEP|%llu|%llu|%.1f|%s|%016llX|%.2f|%s\n",
                        static_cast<unsigned long long>(done),
                        static_cast<unsigned long long>(st->total_count),
                        pct, kstr,
                        static_cast<unsigned long long>(job.entry.pso_key),
                        dt, ok ? "OK" : "FAIL");
            std::fflush(stdout);
        }
    }
    return 0;
}

void run_offline_pso_bake(const std::filesystem::path& isa_dir,
                          const std::filesystem::path& cache_dir,
                          const std::filesystem::path& lib_dir,
                          uint32_t requested_threads,
                          const char* abi_buf) {
    const auto bake_t0 = SteadyClock::now();
    const auto manifest = IsaCache::load_manifest(isa_dir);
    if (manifest.empty()) {
        std::printf("PRECOMPILE_PSO_START|0|0|0|%s\nPRECOMPILE_PSO_DONE|0|0|0|0.00|0.0\n", abi_buf);
        std::fflush(stdout);
        return;
    }

    const std::filesystem::path eff_lib_dir = lib_dir.empty() ? (get_exe_dir() / "cache") : lib_dir;
    const std::filesystem::path lib_path = eff_lib_dir / "dx12_pipeline_library.bin";
    const std::filesystem::path abi_path = eff_lib_dir / "dx12_pipeline_library.abi";
    const std::filesystem::path stamp_path = eff_lib_dir / "dx12_pipeline_library.stamp";
    const std::filesystem::path runtime_variants_path = eff_lib_dir / "runtime_pso_variants.bin";
    const std::filesystem::path manifest_path = isa_dir / "pso_manifest.bin";
    const uint32_t expected_abi = current_lifter_abi_hash();
    char abuf_vs[16]{};
    char abuf_ms[16]{};
    char abuf_cs[16]{};
    std::snprintf(abuf_vs, sizeof(abuf_vs), "%08x", current_lifter_abi_hash_for_profile("vs_6_6"));
    std::snprintf(abuf_ms, sizeof(abuf_ms), "%08x", current_lifter_abi_hash_for_profile("ms_6_6"));
    std::snprintf(abuf_cs, sizeof(abuf_cs), "%08x", current_lifter_abi_hash_for_profile("cs_6_6"));

    // Shared stamp (v=3) synchronized with runtime Dx12PipelineManager::save_pipeline_library().
    auto compute_bake_stamp = [&]() -> std::string {
        return mendoza::gpu::pso_shared::compute_pipeline_library_stamp(
            manifest_path, runtime_variants_path, lib_path, abuf_vs, abuf_ms, abuf_cs);
    };
    {
        std::error_code sec;
        if (std::filesystem::exists(stamp_path, sec) && !sec &&
            std::filesystem::exists(lib_path, sec) && !sec) {
            std::ifstream sifs(stamp_path);
            std::stringstream ss;
            ss << sifs.rdbuf();
            const std::string full_saved = ss.str();
            const std::string saved_key = mendoza::gpu::pso_shared::normalize_stamp_key(full_saved);
            uint64_t saved_eligible = 0;
            {
                std::istringstream lis(full_saved);
                std::string line;
                while (std::getline(lis, line)) {
                    if (!line.empty() && line.back() == '\r') line.pop_back();
                    if (!line.empty() && line.find('=') == std::string::npos) {
                        saved_eligible = std::strtoull(line.c_str(), nullptr, 10);
                    }
                }
            }
            if (saved_eligible > 0u && !saved_key.empty() &&
                saved_key == mendoza::gpu::pso_shared::normalize_stamp_key(compute_bake_stamp())) {
                const double dt = std::chrono::duration<double>(SteadyClock::now() - bake_t0).count();
                const double sz_mb = static_cast<double>(std::filesystem::file_size(lib_path, sec)) / (1024.0 * 1024.0);
                std::printf("PRECOMPILE_PSO_START|%llu|%llu|0|%s\n",
                            static_cast<unsigned long long>(saved_eligible),
                            static_cast<unsigned long long>(saved_eligible),
                            abi_buf);
                std::printf("PRECOMPILE_PSO_DONE|0|%llu|0|%.2f|%.1f\n",
                            static_cast<unsigned long long>(saved_eligible), dt, sz_mb);
                std::fflush(stdout);
                return;
            }
        }
    }

    ID3D12SDKConfiguration1* sdk_cfg = nullptr;
    ID3D12DeviceFactory* dev_factory = nullptr;
    ID3D12Device10* device = nullptr;
    bool mesh_supported = false;
    if (!create_headless_dx12_device(sdk_cfg, dev_factory, device, mesh_supported, false) || !device) {
        spdlog::warn("[mendoza_shader_precompile] --bake-pso skipped: headless DX12 device unavailable");
        std::printf("PRECOMPILE_PSO_START|%llu|0|0|%s\nPRECOMPILE_PSO_DONE|0|0|0|0.00|0.0\n",
                    static_cast<unsigned long long>(manifest.size()), abi_buf);
        std::fflush(stdout);
        if (dev_factory) dev_factory->Release();
        if (sdk_cfg) sdk_cfg->Release();
        return;
    }

    ID3D12RootSignature* root_sig = nullptr;
    std::string rs_err;
    if (FAILED(mendoza::gpu::pso_shared::create_global_bindless_root_signature(device, &root_sig, &rs_err)) || !root_sig) {
        spdlog::error("[mendoza_shader_precompile] --bake-pso RootSignature failed: {}", rs_err);
        device->Release();
        if (dev_factory) dev_factory->Release();
        if (sdk_cfg) sdk_cfg->Release();
        return;
    }

    std::error_code ec;
    bool abi_matches = false;
    if (std::filesystem::exists(abi_path, ec) && !ec) {
        std::ifstream aifs(abi_path);
        uint32_t stored_abi = 0;
        if (aifs >> std::hex >> stored_abi) {
            abi_matches = (stored_abi == expected_abi);
        }
    }

    std::vector<uint8_t> existing_blob;
    ID3D12PipelineLibrary1* pipeline_lib = nullptr;
    if (abi_matches && std::filesystem::exists(lib_path, ec) && !ec) {
        const auto sz = std::filesystem::file_size(lib_path, ec);
        if (!ec && sz > 0 && sz <= mendoza::gpu::pso_shared::kMaxPipelineLibraryBytes) {
            if (read_binary_file(lib_path, existing_blob)) {
                if (FAILED(device->CreatePipelineLibrary(existing_blob.data(), existing_blob.size(), IID_PPV_ARGS(&pipeline_lib)))) {
                    pipeline_lib = nullptr;
                    existing_blob.clear();
                }
            }
        }
    }
    if (!pipeline_lib) {
        if (FAILED(device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&pipeline_lib))) || !pipeline_lib) {
            root_sig->Release();
            device->Release();
            if (dev_factory) dev_factory->Release();
            if (sdk_cfg) sdk_cfg->Release();
            return;
        }
    }

    auto make_dxil_path = [&](const char* prof, uint64_t hash) -> std::filesystem::path {
        char fname[96]{};
        std::snprintf(fname, sizeof(fname), "%s_%016llx_%08x.dxil",
                      prof, static_cast<unsigned long long>(hash),
                      current_lifter_abi_hash_for_profile(prof));
        return cache_dir / fname;
    };

    PsoBakeSharedState st{};
    st.device = device;
    st.root_sig = root_sig;
    st.pipeline_lib = pipeline_lib;
    st.cache_dir = cache_dir;
    st.start_tp = bake_t0;

    uint64_t total_eligible = 0;
    uint64_t lib_hits = 0;
    uint64_t skipped_corrupt = 0;
    uint64_t added_runtime_variants = 0;
    std::unordered_set<uint64_t> seen_cs_hashes;
    std::unordered_set<std::wstring> seen_effective_keys;
    std::unordered_map<uint64_t, const IsaPsoManifestEntry*> manifest_by_key;
    manifest_by_key.reserve(manifest.size());
    std::vector<BakeJob> missing_jobs;
    std::vector<BakeJob> all_eligible_jobs;
    missing_jobs.reserve(manifest.size());
    if (!existing_blob.empty()) all_eligible_jobs.reserve(manifest.size());

    auto probe_and_queue_job = [&](BakeJob&& job) {
        if (!seen_effective_keys.insert(job.effective_key).second) {
            return;
        }
        ++total_eligible;
        bool hit = false;
        if (!existing_blob.empty()) {
            if (job.kind == 1u) {
                std::vector<uint8_t> b0;
                if (read_binary_file(job.stage0_dxil, b0)) {
                    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
                    desc.pRootSignature = root_sig;
                    desc.CS = { b0.data(), b0.size() };
                    ID3D12PipelineState* pso = nullptr;
                    if (SUCCEEDED(pipeline_lib->LoadComputePipeline(job.effective_key.c_str(), &desc, IID_PPV_ARGS(&pso))) && pso) {
                        pso->Release();
                        hit = true;
                    }
                }
            } else if (job.kind == 2u) {
                std::vector<uint8_t> b0, b1;
                if (read_binary_file(job.stage0_dxil, b0) &&
                    (job.stage1_dxil.empty() || read_binary_file(job.stage1_dxil, b1))) {
                    mendoza::gpu::pso_shared::MeshPsoStream stream{};
                    stream.root_sig.inner = root_sig;
                    stream.ms.inner = { b0.data(), b0.size() };
                    D3D12_RT_FORMAT_ARRAY rta{};
                    rta.NumRenderTargets = job.rt_sig.num_rtvs;
                    for (UINT i = 0; i < rta.NumRenderTargets; ++i) {
                        rta.RTFormats[i] = mendoza::gpu::pso_shared::sanitize_rtv_format(job.rt_sig.rtv_formats[i]);
                        if (rta.RTFormats[i] == DXGI_FORMAT_UNKNOWN) {
                            rta.RTFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
                        }
                    }
                    if (!b1.empty() && rta.NumRenderTargets > 0) stream.ps.inner = { b1.data(), b1.size() };
                    stream.blend.inner = mendoza::gpu::pso_shared::sanitize_blend_desc(
                        job.has_blend ? &job.blend_desc : nullptr, rta.RTFormats, rta.NumRenderTargets);
                    stream.sample_mask.inner = UINT_MAX;
                    D3D12_RASTERIZER_DESC rast{};
                    rast.FillMode = D3D12_FILL_MODE_SOLID;
                    rast.CullMode = D3D12_CULL_MODE_NONE;
                    rast.DepthClipEnable = FALSE;
                    stream.rast.inner = rast;
                    stream.rtv_formats.inner = rta;
                    stream.dsv_format.inner = mendoza::gpu::pso_shared::sanitize_dsv_format(job.rt_sig.dsv_format);
                    stream.depth_stencil.inner = mendoza::gpu::pso_shared::sanitize_depth_stencil_desc(
                        job.has_ds ? &job.ds_desc : nullptr, stream.dsv_format.inner);
                    stream.sample_desc.inner.Count = mendoza::gpu::pso_shared::sanitize_sample_count(job.rt_sig.sample_count);
                    stream.sample_desc.inner.Quality = 0;
                    D3D12_PIPELINE_STATE_STREAM_DESC sdesc{ sizeof(stream), &stream };
                    ID3D12PipelineState* pso = nullptr;
                    const HRESULT lhr = pipeline_lib->LoadPipeline(job.effective_key.c_str(), &sdesc, IID_PPV_ARGS(&pso));
                    if (SUCCEEDED(lhr) && pso) {
                        pso->Release();
                        hit = true;
                    } else {
                        static int ms_load_err_logs = 0;
                        if (ms_load_err_logs < 3) {
                            ++ms_load_err_logs;
                            spdlog::warn("[mendoza_shader_precompile] MS LoadPipeline miss pso=0x{:016X} hr=0x{:08X}",
                                         static_cast<unsigned long long>(job.entry.pso_key),
                                         static_cast<unsigned>(lhr));
                        }
                    }
                }
            } else if (job.kind == 3u) {
                std::vector<uint8_t> b0, b1;
                if (read_binary_file(job.stage0_dxil, b0) &&
                    (job.stage1_dxil.empty() || read_binary_file(job.stage1_dxil, b1))) {
                    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
                    desc.pRootSignature = root_sig;
                    desc.VS = { b0.data(), b0.size() };
                    if (job.rt_sig.is_rectlist != 0u) {
                        const auto& gs = get_or_compile_rectlist_gs(st, job.vs_param_cnt);
                        if (!gs.empty()) desc.GS = { gs.data(), gs.size() };
                    }
                    desc.NumRenderTargets = job.rt_sig.num_rtvs;
                    for (UINT i = 0; i < desc.NumRenderTargets; ++i) {
                        desc.RTVFormats[i] = mendoza::gpu::pso_shared::sanitize_rtv_format(job.rt_sig.rtv_formats[i]);
                        if (desc.RTVFormats[i] == DXGI_FORMAT_UNKNOWN) {
                            desc.RTVFormats[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
                        }
                    }
                    if (!b1.empty() && desc.NumRenderTargets > 0) desc.PS = { b1.data(), b1.size() };
                    desc.BlendState = mendoza::gpu::pso_shared::sanitize_blend_desc(
                        job.has_blend ? &job.blend_desc : nullptr, desc.RTVFormats, desc.NumRenderTargets);
                    desc.SampleMask = UINT_MAX;
                    D3D12_RASTERIZER_DESC rast{};
                    rast.FillMode = D3D12_FILL_MODE_SOLID;
                    rast.CullMode = D3D12_CULL_MODE_NONE;
                    rast.DepthClipEnable = FALSE;
                    desc.RasterizerState = rast;
                    desc.InputLayout = { nullptr, 0 };
                    desc.PrimitiveTopologyType = mendoza::gpu::pso_shared::sanitize_cache_topo_type(job.rt_sig.topo_type);
                    desc.DSVFormat = mendoza::gpu::pso_shared::sanitize_dsv_format(job.rt_sig.dsv_format);
                    desc.DepthStencilState = mendoza::gpu::pso_shared::sanitize_depth_stencil_desc(
                        job.has_ds ? &job.ds_desc : nullptr, desc.DSVFormat);
                    desc.SampleDesc.Count = mendoza::gpu::pso_shared::sanitize_sample_count(job.rt_sig.sample_count);
                    desc.SampleDesc.Quality = 0;
                    ID3D12PipelineState* pso = nullptr;
                    if (SUCCEEDED(pipeline_lib->LoadGraphicsPipeline(job.effective_key.c_str(), &desc, IID_PPV_ARGS(&pso))) && pso) {
                        pso->Release();
                        hit = true;
                    }
                }
            }
        }
        if (!existing_blob.empty()) {
            all_eligible_jobs.push_back(job);
        }
        if (hit) {
            ++lib_hits;
        } else {
            missing_jobs.push_back(std::move(job));
        }
    };

    auto build_gfx_or_ms_job = [&](const IsaPsoManifestEntry& e,
                                   bool is_ms,
                                   const OfflineRtSignature& sig,
                                   bool has_blend, const D3D12_BLEND_DESC& blend_desc,
                                   bool has_ds, const D3D12_DEPTH_STENCIL_DESC& ds_desc,
                                   BakeJob& out_job) -> bool {
        out_job = BakeJob{};
        out_job.entry = e;
        out_job.rt_sig = sig;
        out_job.sig_h = mendoza::gpu::pso_shared::fnv1a_bytes(&sig, sizeof(sig));
        out_job.has_blend = has_blend;
        if (has_blend) out_job.blend_desc = blend_desc;
        out_job.has_ds = has_ds;
        if (has_ds) {
            out_job.ds_desc = ds_desc;
            out_job.ds_key_h = mendoza::gpu::pso_shared::hash_ds_desc(ds_desc);
        }
    bool has_a8_rtv = false;
    DXGI_FORMAT eff_rtv[8]{};
    const uint8_t eff_nrtv = (std::min<uint8_t>)(sig.num_rtvs, 8u);
    for (uint8_t i = 0; i < eff_nrtv; ++i) {
        eff_rtv[i] = mendoza::gpu::pso_shared::sanitize_rtv_format(sig.rtv_formats[i]);
        if (eff_rtv[i] == DXGI_FORMAT_UNKNOWN) {
            eff_rtv[i] = DXGI_FORMAT_R8G8B8A8_UNORM;
        }
        if (eff_rtv[i] == DXGI_FORMAT_A8_UNORM) {
            has_a8_rtv = true;
        }
    }
    const DXGI_FORMAT eff_dsv = mendoza::gpu::pso_shared::sanitize_dsv_format(sig.dsv_format);
    const D3D12_BLEND_DESC eff_blend = mendoza::gpu::pso_shared::sanitize_blend_desc(
        has_blend ? &blend_desc : nullptr, eff_rtv, eff_nrtv);
    const D3D12_DEPTH_STENCIL_DESC eff_ds = mendoza::gpu::pso_shared::sanitize_depth_stencil_desc(
        has_ds ? &ds_desc : nullptr, eff_dsv);
    if (is_ms) {
        if (e.ms_hash == 0u || !mesh_supported) return false;
        out_job.kind = 2u;
        out_job.stage0_dxil = make_dxil_path("ms_6_6", e.ms_hash);
        if (!std::filesystem::exists(out_job.stage0_dxil, ec) || ec) return false;
        const auto sz0 = std::filesystem::file_size(out_job.stage0_dxil, ec);
        if (ec || sz0 < 64u) return false;
        uint64_t total_b = sz0;
        if (e.ps_hash != 0u) {
            out_job.stage1_dxil = make_dxil_path("ps_6_6", e.ps_hash);
            if (!std::filesystem::exists(out_job.stage1_dxil, ec) || ec) return false;
            const auto sz1 = std::filesystem::file_size(out_job.stage1_dxil, ec);
            if (ec || sz1 < 64u) return false;
            total_b += sz1;
        }
        out_job.dxil_bytes = static_cast<uint32_t>((std::min<uint64_t>)(total_b, UINT32_MAX));
        out_job.effective_key = mendoza::gpu::pso_shared::apply_state_key_suffix(
            mendoza::gpu::pso_shared::apply_a8_key_suffix(
                mendoza::gpu::pso_shared::make_lib_key_w("M5", e.pso_key, out_job.sig_h, out_job.ds_key_h),
                has_a8_rtv),
            eff_blend, eff_ds);
        return true;
    }
    if (e.vs_hash == 0u) return false;
    out_job.kind = 3u;
    out_job.stage0_dxil = make_dxil_path("vs_6_6", e.vs_hash);
    if (!std::filesystem::exists(out_job.stage0_dxil, ec) || ec) return false;
    const auto sz0 = std::filesystem::file_size(out_job.stage0_dxil, ec);
    if (ec || sz0 < 64u) return false;
    uint64_t total_b = sz0;
    if (e.ps_hash != 0u) {
        out_job.stage1_dxil = make_dxil_path("ps_6_6", e.ps_hash);
        if (!std::filesystem::exists(out_job.stage1_dxil, ec) || ec) return false;
        const auto sz1 = std::filesystem::file_size(out_job.stage1_dxil, ec);
        if (ec || sz1 < 64u) return false;
        total_b += sz1;
    }
    if (sig.is_rectlist != 0u) {
        char isa_name[64]{};
        std::snprintf(isa_name, sizeof(isa_name), "isa_vs_%016llx.bin",
                      static_cast<unsigned long long>(e.vs_hash));
        std::vector<uint8_t> vs_isa;
        if (read_binary_file(isa_dir / isa_name, vs_isa)) {
            out_job.vs_param_cnt = mendoza::gpu::pso_shared::compute_vs_param_count(vs_isa);
        }
    }
    out_job.dxil_bytes = static_cast<uint32_t>((std::min<uint64_t>)(total_b, UINT32_MAX));
    out_job.effective_key = mendoza::gpu::pso_shared::apply_state_key_suffix(
        mendoza::gpu::pso_shared::apply_a8_key_suffix(
            mendoza::gpu::pso_shared::make_lib_key_w(sig.is_rectlist ? "G4R2" : "G4", e.pso_key, out_job.sig_h, out_job.ds_key_h),
            has_a8_rtv),
        eff_blend, eff_ds);
    return true;
    };

    for (const auto& e : manifest) {
        if (e.pso_key == 0u) continue;
        manifest_by_key[e.pso_key] = &e;
        const bool is_cs = (e.flags & kIsaPsoFlagCompute) != 0u;
        const bool is_ms = (e.flags & kIsaPsoFlagMesh) != 0u;
        if (is_ms && !mesh_supported) continue;

        if (is_cs) {
            if (e.cs_hash == 0u) continue;
            if (!seen_cs_hashes.insert(e.cs_hash).second) continue;
            BakeJob job{};
            job.entry = e;
            job.kind = 1u;
            job.stage0_dxil = make_dxil_path("cs_6_6", e.cs_hash);
            if (!std::filesystem::exists(job.stage0_dxil, ec) || ec) continue;
            job.dxil_bytes = static_cast<uint32_t>(std::filesystem::file_size(job.stage0_dxil, ec));
            if (ec || job.dxil_bytes < 64u) continue;
            job.effective_key = mendoza::gpu::pso_shared::make_lib_key_w("CS2", e.cs_hash, 0u);
            probe_and_queue_job(std::move(job));
            continue;
        }

        if ((e.flags & kIsaPsoFlagHasRtSig) == 0u) continue;
        if (mendoza::gpu::pso_shared::is_manifest_entry_rt_corrupt(
                e.num_rtvs, e.topo_type, e.rtv_formats, e.dsv_format, e.ps_hash)) {
            ++skipped_corrupt;
            continue;
        }

        OfflineRtSignature sig{};
        sig.num_rtvs = (std::min<uint8_t>)(e.num_rtvs, 8u);
        sig.topo_type = e.topo_type;
        sig.sample_count = e.sample_count > 0u ? e.sample_count : 1u;
        sig.is_rectlist = e.is_rectlist;
        for (uint8_t i = 0; i < 8u; ++i) {
            sig.rtv_formats[i] = static_cast<DXGI_FORMAT>(e.rtv_formats[i]);
        }
        sig.dsv_format = static_cast<DXGI_FORMAT>(e.dsv_format);

        D3D12_BLEND_DESC blend_desc{};
        bool has_blend = false;
        if ((e.flags & kIsaPsoFlagHasBlend) != 0u && e.blend_bytes_sz == sizeof(D3D12_BLEND_DESC)) {
            std::memcpy(&blend_desc, e.blend_bytes, sizeof(D3D12_BLEND_DESC));
            has_blend = true;
        }
        D3D12_DEPTH_STENCIL_DESC ds_desc{};
        bool has_ds = false;
        if ((e.flags & kIsaPsoFlagHasDs) != 0u && e.ds_bytes_sz == sizeof(D3D12_DEPTH_STENCIL_DESC)) {
            std::memcpy(&ds_desc, e.ds_bytes, sizeof(D3D12_DEPTH_STENCIL_DESC));
            has_ds = true;
        }

        BakeJob job{};
        if (build_gfx_or_ms_job(e, is_ms, sig, has_blend, blend_desc, has_ds, ds_desc, job)) {
            probe_and_queue_job(std::move(job));
        }
    }

    // Consume runtime_pso_variants.bin captured by real gameplay runs.
    const auto runtime_variants = mendoza::gpu::pso_shared::load_runtime_pso_variants(runtime_variants_path);
    for (const auto& rv : runtime_variants) {
        if (rv.pso_key == 0u) continue;
        auto mit = manifest_by_key.find(rv.pso_key);
        if (mit == manifest_by_key.end() || !mit->second) continue;
        const IsaPsoManifestEntry& e = *mit->second;
        if ((e.flags & kIsaPsoFlagCompute) != 0u) continue;
        const bool is_ms = (rv.flags & mendoza::gpu::pso_shared::kRuntimeVariantFlagMesh) != 0u ||
                           (e.flags & kIsaPsoFlagMesh) != 0u;
        if (mendoza::gpu::pso_shared::is_manifest_entry_rt_corrupt(
                rv.num_rtvs, rv.topo_type, rv.rtv_formats, rv.dsv_format, e.ps_hash)) {
            ++skipped_corrupt;
            continue;
        }
        OfflineRtSignature sig{};
        sig.num_rtvs = (std::min<uint8_t>)(rv.num_rtvs, 8u);
        sig.topo_type = rv.topo_type;
        sig.sample_count = rv.sample_count > 0u ? rv.sample_count : 1u;
        sig.is_rectlist = (rv.flags & mendoza::gpu::pso_shared::kRuntimeVariantFlagRect) != 0u ? 1u : rv.is_rectlist;
        for (uint8_t i = 0; i < 8u; ++i) {
            sig.rtv_formats[i] = static_cast<DXGI_FORMAT>(rv.rtv_formats[i]);
        }
        sig.dsv_format = static_cast<DXGI_FORMAT>(rv.dsv_format);
        const bool has_blend = (rv.flags & mendoza::gpu::pso_shared::kRuntimeVariantFlagBlend) != 0u;
        const bool has_ds    = (rv.flags & mendoza::gpu::pso_shared::kRuntimeVariantFlagDs) != 0u;
        BakeJob job{};
        if (build_gfx_or_ms_job(e, is_ms, sig, has_blend, rv.blend_desc, has_ds, rv.ds_desc, job)) {
            const size_t before = seen_effective_keys.size();
            probe_and_queue_job(std::move(job));
            if (seen_effective_keys.size() > before) {
                ++added_runtime_variants;
            }
        }
    }
    if (skipped_corrupt > 0u || added_runtime_variants > 0u) {
        spdlog::warn("[mendoza_shader_precompile] Manifest hygiene: skipped_corrupt={} added_runtime_variants={} total_eligible={}",
                     static_cast<unsigned long long>(skipped_corrupt),
                     static_cast<unsigned long long>(added_runtime_variants),
                     static_cast<unsigned long long>(total_eligible));
    }

    std::printf("PRECOMPILE_PSO_START|%llu|%llu|%llu|%s\n",
                static_cast<unsigned long long>(total_eligible),
                static_cast<unsigned long long>(lib_hits),
                static_cast<unsigned long long>(missing_jobs.size()),
                abi_buf);
    std::fflush(stdout);

    auto run_bake_batch = [&](std::vector<BakeJob>& batch) {
        std::sort(batch.begin(), batch.end(), [](const BakeJob& a, const BakeJob& b) {
            return a.dxil_bytes < b.dxil_bytes;
        });
        st.jobs.clear();
        st.giant_active = 0;
        st.mega_active = 0;
        st.total_count = total_eligible;
        st.done_count.store(lib_hits, std::memory_order_relaxed);
        for (auto& j : batch) st.jobs.push_back(std::move(j));

        uint32_t hw = std::thread::hardware_concurrency();
        if (hw == 0u) hw = 8u;
        const uint32_t workers = requested_threads > 0u
            ? std::clamp(requested_threads, 1u, 16u)
            : std::clamp(hw > 2u ? (hw - 2u) : hw, 4u, 12u);
        const uint32_t spawn = (std::min<uint32_t>)(workers, static_cast<uint32_t>(st.jobs.size()));

        std::vector<HANDLE> handles;
        handles.reserve(spawn);
        for (uint32_t i = 0; i < spawn; ++i) {
            HANDLE h = CreateThread(nullptr, kWorkerStackBytes, &pso_bake_worker_proc, &st,
                                    STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
            if (h) handles.push_back(h);
        }
        if (handles.empty()) {
            pso_bake_worker_proc(&st);
        } else {
            WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), TRUE, INFINITE);
            for (HANDLE h : handles) CloseHandle(h);
        }
    };

    if (!missing_jobs.empty()) {
        run_bake_batch(missing_jobs);

        // Auto-recompact into a fresh ID3D12PipelineLibrary1 if existing blob suffered E_INVALIDARG collisions.
        const uint64_t invalidarg_cnt = st.store_invalidarg_count.load(std::memory_order_relaxed);
        if (invalidarg_cnt > 0u && !existing_blob.empty() && !all_eligible_jobs.empty()) {
            spdlog::warn("[mendoza_shader_precompile] Detected {} E_INVALIDARG StorePipeline collisions; recompacting fresh pipeline library ({} PSOs)",
                         static_cast<unsigned long long>(invalidarg_cnt),
                         static_cast<unsigned long long>(all_eligible_jobs.size()));
            ID3D12PipelineLibrary1* fresh_lib = nullptr;
            if (SUCCEEDED(device->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(&fresh_lib))) && fresh_lib) {
                pipeline_lib->Release();
                pipeline_lib = fresh_lib;
                st.pipeline_lib = fresh_lib;
                existing_blob.clear();
                lib_hits = 0;
                st.baked_ok.store(0, std::memory_order_relaxed);
                st.baked_fail.store(0, std::memory_order_relaxed);
                st.store_invalidarg_count.store(0, std::memory_order_relaxed);
                run_bake_batch(all_eligible_jobs);
            }
        }

        const uint64_t newly_baked = st.baked_ok.load(std::memory_order_relaxed);
        double saved_mb = static_cast<double>(existing_blob.size()) / (1024.0 * 1024.0);
        if (newly_baked > 0u) {
            const SIZE_T needed = pipeline_lib->GetSerializedSize();
            if (needed > 0u && needed <= mendoza::gpu::pso_shared::kMaxPipelineLibraryBytes) {
                std::vector<uint8_t> out(needed);
                if (SUCCEEDED(pipeline_lib->Serialize(out.data(), out.size()))) {
                    DWORD write_err = ERROR_SUCCESS;
                    if (mendoza::gpu::pso_shared::atomic_write_file_w(lib_path, out.data(), out.size(), &write_err)) {
                        char abuf[16]{};
                        const int alen = std::snprintf(abuf, sizeof(abuf), "%08x\n", expected_abi);
                        DWORD abi_err = ERROR_SUCCESS;
                        if (alen > 0 && !mendoza::gpu::pso_shared::atomic_write_file_w(
                                abi_path, abuf, static_cast<size_t>(alen), &abi_err)) {
                            spdlog::warn("[PrecompilePSO] Atomic write of {} failed (GetLastError={})",
                                         abi_path.string(), abi_err);
                        }
                        saved_mb = static_cast<double>(out.size()) / (1024.0 * 1024.0);
                    } else {
                        spdlog::warn("[PrecompilePSO] Atomic save of {} failed (GetLastError={})",
                                     lib_path.string(), write_err);
                    }
                }
            }
        }
        const uint64_t fail_cnt = st.baked_fail.load(std::memory_order_relaxed);
        if (fail_cnt == 0u && total_eligible > 0u) {
            const std::string stamp_txt = compute_bake_stamp() + "\n" + std::to_string(total_eligible) + "\n";
            DWORD stamp_err = ERROR_SUCCESS;
            if (!mendoza::gpu::pso_shared::atomic_write_file_w(
                    stamp_path, stamp_txt.data(), stamp_txt.size(), &stamp_err)) {
                spdlog::warn("[PrecompilePSO] Atomic write of {} failed (GetLastError={})",
                             stamp_path.string(), stamp_err);
            }
        }
        const double dt = std::chrono::duration<double>(SteadyClock::now() - bake_t0).count();
        std::printf("PRECOMPILE_PSO_DONE|%llu|%llu|%llu|%.2f|%.1f\n",
                    static_cast<unsigned long long>(newly_baked),
                    static_cast<unsigned long long>(lib_hits),
                    static_cast<unsigned long long>(fail_cnt),
                    dt, saved_mb);
        std::fflush(stdout);
    } else {
        if (total_eligible > 0u) {
            const std::string stamp_txt = compute_bake_stamp() + "\n" + std::to_string(total_eligible) + "\n";
            DWORD stamp_err = ERROR_SUCCESS;
            if (!mendoza::gpu::pso_shared::atomic_write_file_w(
                    stamp_path, stamp_txt.data(), stamp_txt.size(), &stamp_err)) {
                spdlog::warn("[PrecompilePSO] Atomic write of {} failed (GetLastError={})",
                             stamp_path.string(), stamp_err);
            }
        }
        const double dt = std::chrono::duration<double>(SteadyClock::now() - bake_t0).count();
        const double sz_mb = static_cast<double>(existing_blob.size()) / (1024.0 * 1024.0);
        std::printf("PRECOMPILE_PSO_DONE|0|%llu|0|%.2f|%.1f\n",
                    static_cast<unsigned long long>(lib_hits), dt, sz_mb);
        std::fflush(stdout);
    }

    if (st.dxc_initialized) {
        DxilCompiler::instance().shutdown();
    }
    pipeline_lib->Release();
    root_sig->Release();
    device->Release();
    if (dev_factory) dev_factory->Release();
    if (sdk_cfg) sdk_cfg->Release();
}

} // namespace

int main(int argc, char** argv) {
    // Route all spdlog diagnostics strictly to stderr so stdout stays 100% pure
    // for the PRECOMPILE_START / PRECOMPILE_STEP / PRECOMPILE_DONE protocol.
    try {
        auto err_logger = spdlog::stderr_color_mt("precompile");
        err_logger->set_level(spdlog::level::warn);
        spdlog::set_default_logger(err_logger);
    } catch (...) {
        spdlog::set_level(spdlog::level::err);
    }

    std::filesystem::path isa_dir   = default_isa_cache_dir();
    std::filesystem::path cache_dir = default_shader_cache_dir();
    std::filesystem::path lib_dir;
    std::filesystem::path dump_hlsl_dir;
    uint32_t requested_threads = 0;
    bool offline_o3 = false;
    bool bake_pso   = false;
    bool audit_3d   = false;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--isa-dir" && i + 1 < argc) {
            isa_dir = argv[++i];
        } else if (a == "--cache-dir" && i + 1 < argc) {
            cache_dir = argv[++i];
        } else if (a == "--lib-dir" && i + 1 < argc) {
            lib_dir = argv[++i];
        } else if (a == "--dump-hlsl" && i + 1 < argc) {
            dump_hlsl_dir = argv[++i];
        } else if (a == "--threads" && i + 1 < argc) {
            requested_threads = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (a == "--o3") {
            offline_o3 = true;
        } else if (a == "--bake-pso") {
            bake_pso = true;
        } else if (a == "--audit-3d") {
            audit_3d = true;
        } else if (a == "--verbose") {
            spdlog::set_level(spdlog::level::info);
        } else if (a == "--help" || a == "-h") {
            std::fprintf(stderr,
                         "Usage: mendoza_shader_precompile [--isa-dir DIR] [--cache-dir DIR] [--lib-dir DIR] [--threads N] [--o3] [--bake-pso] [--audit-3d] [--verbose]\n");
            return 0;
        }
    }

    const auto t0 = SteadyClock::now();

    char abi_buf[64]{};
    std::snprintf(abi_buf, sizeof(abi_buf), "%08X-%08X-%08X",
                  current_lifter_abi_hash_for_profile("vs_6_6"),
                  current_lifter_abi_hash_for_profile("ms_6_6"),
                  current_lifter_abi_hash_for_profile("cs_6_6"));

    const auto all_blobs = IsaCache::enumerate_blobs(isa_dir);

    if (audit_3d) {
        struct KeyBlobSpec {
            const char* label;
            IsaStageKind stage;
            uint64_t hash;
        };
        static const KeyBlobSpec kKeyBlobs[] = {
            { "Depth op=45 (pso=0xBBA661076A102811) MS", IsaStageKind::Mesh,   0xf53e81fca79f6b15ULL },
            { "GBuf0 op=723 (pso=0xF74B4580BF018A5F) MS", IsaStageKind::Mesh,  0xe805d903c71d5dc3ULL },
            { "GBuf0 op=723 (pso=0xF74B4580BF018A5F) PS", IsaStageKind::Pixel, 0xebba9532adcf8deaULL },
            { "GBuf0 op=766 MS",                          IsaStageKind::Mesh,  0xc2c869457130551aULL },
            { "GBuf0 op=796 MS",                          IsaStageKind::Mesh,  0xaa5d79faa9143dd1ULL },
            { "TDR f=6311 (pso=0x4A444A01A5C399FD) VS",   IsaStageKind::Vertex,0x46320bca0ea9b751ULL },
            { "TDR f=6311 (pso=0x4A444A01A5C399FD) PS",   IsaStageKind::Pixel, 0xe220e9e1f4cb4519ULL },
            { "UI rayas (pso=0x6EEC6A480BC68FEB) PS",     IsaStageKind::Pixel, 0x8a9328353d388e99ULL },
        };

        std::unordered_map<std::string, uint64_t> global_fb;
        std::unordered_map<std::string, uint64_t> stage_fb[4]; // 0=MS, 1=PS, 2=VS, 3=CS
        uint64_t stage_blobs[4]{}, stage_insts[4]{}, stage_dec_unk[4]{}, stage_ir_unk[4]{};
        uint64_t total_blobs = 0, decode_fail = 0, cfg_fail = 0, ir_fail = 0;

        auto stage_slot = [](IsaStageKind k) -> int {
            switch (k) {
                case IsaStageKind::Mesh:    return 0;
                case IsaStageKind::Pixel:   return 1;
                case IsaStageKind::Vertex:  return 2;
                case IsaStageKind::Compute: return 3;
                default:                    return -1;
            }
        };
        static const char* kStageNames[4] = { "MS", "PS", "VS", "CS" };

        auto print_sorted_map = [](const std::unordered_map<std::string, uint64_t>& m, size_t max_rows) {
            std::vector<std::pair<std::string, uint64_t>> rows(m.begin(), m.end());
            std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
                if (a.second != b.second) return a.second > b.second;
                return a.first < b.first;
            });
            if (rows.empty()) {
                std::printf("  (none)\n");
                return;
            }
            const size_t n = (std::min)(rows.size(), max_rows);
            for (size_t i = 0; i < n; ++i) {
                std::printf("  %8llu  %s\n", static_cast<unsigned long long>(rows[i].second), rows[i].first.c_str());
            }
            if (rows.size() > max_rows) {
                std::printf("  ... (%zu more entries)\n", rows.size() - max_rows);
            }
        };

        std::printf("=== MENDOZA --audit-3d STATIC LIFTER AUDIT ===\n");
        std::printf("ISA dir: %s | Blobs found: %zu | ABI: %s\n\n",
                    isa_dir.string().c_str(), all_blobs.size(), abi_buf);
        std::printf("--- KEY BLOBS ---\n");

        for (const auto& b : all_blobs) {
            const int sidx = stage_slot(b.stage);
            if (sidx < 0) continue;
            ++total_blobs;
            ++stage_blobs[sidx];

            std::vector<uint8_t> raw;
            if (!IsaCache::load_stage_blob(b.file_path, raw) || raw.size() < 4u) {
                ++decode_fail;
                continue;
            }
            XboxShaderStageInfo si{};
            si.stage          = to_shader_stage(b.stage);
            si.code_ptr       = raw.data();
            si.code_size      = raw.size();
            si.prologue_bytes = detect_xbox_shader_prologue(raw.data(), raw.size());

            Rdna2DecodedProgram dec{};
            if (!decode_rdna2_shader(si, dec)) {
                ++decode_fail;
                continue;
            }
            stage_insts[sidx] += dec.instructions.size();
            stage_dec_unk[sidx] += dec.unknown_opcodes;

            std::unordered_map<std::string, uint64_t> local_fb;
            for (const auto& di : dec.instructions) {
                if (di.encoding == Rdna2Encoding::Unknown) {
                    char ubuf[64]{};
                    std::snprintf(ubuf, sizeof(ubuf), "DECODER_UNK:0x%08X", di.raw_words[0]);
                    ++local_fb[ubuf];
                }
            }

            Rdna2Cfg cfg{};
            if (!build_rdna2_cfg(dec, cfg)) {
                ++cfg_fail;
                continue;
            }
            IrProgram ir{};
            if (!build_rdna2_ir(dec, cfg, ir, &local_fb)) {
                ++ir_fail;
                continue;
            }
            stage_ir_unk[sidx] += ir.unknown_inst_count;

            for (const auto& kv : local_fb) {
                global_fb[kv.first] += kv.second;
                stage_fb[sidx][kv.first] += kv.second;
            }

            for (const auto& kb : kKeyBlobs) {
                if (kb.stage == b.stage && kb.hash == b.hash) {
                    uint64_t fb_sum = 0;
                    for (const auto& kv : local_fb) fb_sum += kv.second;
                    std::printf("[KEY] %s | %s (%zu B) | insts=%zu dec_unk=%u ir_unk=%u fb_total=%llu | ms_thr=%u verts=%u prims=%u\n",
                                kb.label, b.file_path.filename().string().c_str(), raw.size(),
                                dec.instructions.size(), dec.unknown_opcodes, ir.unknown_inst_count,
                                static_cast<unsigned long long>(fb_sum),
                                ir.ms_threads_x, ir.ms_max_verts, ir.ms_max_prims);
                    print_sorted_map(local_fb, 40u);
                }
            }
        }

        std::printf("\n--- CORPUS SUMMARY ---\n");
        std::printf("Total blobs=%llu | decode_fail=%llu | cfg_fail=%llu | ir_fail=%llu\n",
                    static_cast<unsigned long long>(total_blobs),
                    static_cast<unsigned long long>(decode_fail),
                    static_cast<unsigned long long>(cfg_fail),
                    static_cast<unsigned long long>(ir_fail));
        for (int s = 0; s < 4; ++s) {
            uint64_t fb_sum = 0;
            for (const auto& kv : stage_fb[s]) fb_sum += kv.second;
            std::printf("  Stage %-2s: blobs=%4llu insts=%7llu dec_unk=%4llu ir_unk=%4llu fb_total=%6llu distinct_fb=%zu\n",
                        kStageNames[s],
                        static_cast<unsigned long long>(stage_blobs[s]),
                        static_cast<unsigned long long>(stage_insts[s]),
                        static_cast<unsigned long long>(stage_dec_unk[s]),
                        static_cast<unsigned long long>(stage_ir_unk[s]),
                        static_cast<unsigned long long>(fb_sum),
                        stage_fb[s].size());
        }

        std::printf("\n--- GLOBAL FALLBACK / UNKNOWN OPCODES (SORTED BY FREQUENCY) ---\n");
        print_sorted_map(global_fb, 120u);
        for (int s = 0; s < 4; ++s) {
            std::printf("\n--- STAGE %s FALLBACK / UNKNOWN OPCODES ---\n", kStageNames[s]);
            print_sorted_map(stage_fb[s], 60u);
        }
        std::fflush(stdout);
        return 0;
    }

    // Fast path: empty isa_cache -> exit immediately (< 0.05 s) without loading DXC.
    if (all_blobs.empty()) {
        std::printf("PRECOMPILE_START|0|0|0|%s\n", abi_buf);
        std::fflush(stdout);
        const double dt = std::chrono::duration<double>(SteadyClock::now() - t0).count();
        std::printf("PRECOMPILE_DONE|0|0|0|%.2f\n", dt);
        std::fflush(stdout);
        return 0;
    }

    // Check which blobs already have a valid cached DXIL on disk for the active per-stage ABI.
    std::error_code ec;
    std::vector<IsaBlobEntry> missing_fast;
    std::vector<IsaBlobEntry> missing_giant;
    missing_fast.reserve(all_blobs.size());
    uint64_t cached_count = 0;

    for (const auto& b : all_blobs) {
        const char* prof = isa_stage_dxc_profile(b.stage);
        char fname[96]{};
        std::snprintf(fname, sizeof(fname), "%s_%016llx_%08x.dxil",
                      prof,
                      static_cast<unsigned long long>(b.hash),
                      current_lifter_abi_hash_for_profile(prof));
        const auto dxil_path = cache_dir / fname;
        if (std::filesystem::exists(dxil_path, ec) && !ec) {
            const auto sz = std::filesystem::file_size(dxil_path, ec);
            if (!ec && sz >= 64u) {
                ++cached_count;
                continue;
            }
        }
        if (b.byte_size >= kMegaStageBytesThreshold) {
            missing_giant.push_back(b);
        } else {
            missing_fast.push_back(b);
        }
    }

    const uint64_t total_count   = static_cast<uint64_t>(all_blobs.size());
    const uint64_t missing_count = static_cast<uint64_t>(missing_fast.size() + missing_giant.size());

    std::printf("PRECOMPILE_START|%llu|%llu|%llu|%s\n",
                static_cast<unsigned long long>(total_count),
                static_cast<unsigned long long>(cached_count),
                static_cast<unsigned long long>(missing_count),
                abi_buf);
    std::fflush(stdout);

    // Fast path: 100% DXIL cached -> skip DXC spin-up; still run --bake-pso if requested.
    if (missing_count == 0u) {
        if (bake_pso) {
            run_offline_pso_bake(isa_dir, cache_dir, lib_dir, requested_threads, abi_buf);
        }
        const double dt = std::chrono::duration<double>(SteadyClock::now() - t0).count();
        std::printf("PRECOMPILE_DONE|0|%llu|0|%.2f\n",
                    static_cast<unsigned long long>(cached_count), dt);
        std::fflush(stdout);
        return 0;
    }

    // Initialize DXIL translator (loads dxcompiler.dll + dxil.dll).
    uint32_t hw_threads = std::thread::hardware_concurrency();
    if (hw_threads == 0u) hw_threads = 4u;
    // Use physical-core-friendly parallelism: fast shaders up to 12 threads,
    // giant shaders (>= 320 KB HLSL) capped at 6 slots to avoid L3/RAM thrashing on 8C/16T 24 GB host.
    uint32_t total_workers = requested_threads > 0u
        ? std::clamp(requested_threads, 1u, 16u)
        : std::clamp(hw_threads > 2u ? (hw_threads - 2u) : hw_threads, 2u, 12u);
    const uint32_t giant_slots = requested_threads > 0u
        ? std::clamp(requested_threads, 1u, 8u)
        : std::clamp(hw_threads / 2u, 2u, 6u);

    if (!DxilTranslator::instance().initialize(cache_dir, total_workers)) {
        std::fprintf(stderr, "[mendoza_shader_precompile] ERROR: DxilTranslator::initialize failed\n");
        const double dt = std::chrono::duration<double>(SteadyClock::now() - t0).count();
        std::printf("PRECOMPILE_DONE|0|%llu|%llu|%.2f\n",
                    static_cast<unsigned long long>(cached_count),
                    static_cast<unsigned long long>(missing_count), dt);
        std::fflush(stdout);
        return 2;
    }
    DxilCompiler::instance().set_max_concurrent_giants(giant_slots);

    // Sort lightest shaders first so progress ticks rapidly right from the start.
    auto by_size_asc = [](const IsaBlobEntry& a, const IsaBlobEntry& b) {
        if (a.byte_size != b.byte_size) return a.byte_size < b.byte_size;
        return a.hash < b.hash;
    };
    std::sort(missing_fast.begin(), missing_fast.end(), by_size_asc);
    std::sort(missing_giant.begin(), missing_giant.end(), by_size_asc);

    PrecompileSharedState st{};
    st.start_tp     = t0;
    st.total_count  = total_count;
    st.cached_count = cached_count;
    st.done_count.store(cached_count, std::memory_order_relaxed);
    st.offline_o3    = offline_o3;
    st.cache_dir     = cache_dir;
    st.dump_hlsl_dir = dump_hlsl_dir;
    if (!dump_hlsl_dir.empty()) {
        std::error_code dump_ec;
        std::filesystem::create_directories(dump_hlsl_dir, dump_ec);
    }
    for (auto& b : missing_fast)  st.fast_queue.push_back(std::move(b));
    for (auto& b : missing_giant) st.giant_queue.push_back(std::move(b));

    const uint32_t spawn_workers = (std::min<uint32_t>)(
        total_workers, static_cast<uint32_t>(missing_count));

    std::vector<WorkerArg> args;
    args.reserve(spawn_workers);
    std::vector<HANDLE> handles;
    handles.reserve(spawn_workers);

    for (uint32_t i = 0; i < spawn_workers; ++i) {
        args.push_back(WorkerArg{ &st, true });
    }

    for (auto& a : args) {
        HANDLE h = CreateThread(nullptr, kWorkerStackBytes, &worker_proc, &a,
                                STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (h) {
            handles.push_back(h);
        }
    }

    if (handles.empty()) {
        // Fallback synchronous execution on main thread if CreateThread failed.
        WorkerArg sync_arg{ &st, true };
        while (!st.fast_queue.empty()) {
            st.giant_queue.push_back(std::move(st.fast_queue.front()));
            st.fast_queue.pop_front();
        }
        worker_proc(&sync_arg);
    } else {
        // Wait in chunks of MAXIMUM_WAIT_OBJECTS (64).
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), TRUE, INFINITE);
        for (HANDLE h : handles) CloseHandle(h);
    }

    DxilTranslator::instance().shutdown();

    if (bake_pso) {
        run_offline_pso_bake(isa_dir, cache_dir, lib_dir, requested_threads, abi_buf);
    }

    const double dt = std::chrono::duration<double>(SteadyClock::now() - t0).count();
    std::printf("PRECOMPILE_DONE|%llu|%llu|%llu|%.2f\n",
                static_cast<unsigned long long>(st.ok_count.load(std::memory_order_relaxed)),
                static_cast<unsigned long long>(cached_count),
                static_cast<unsigned long long>(st.fail_count.load(std::memory_order_relaxed)),
                dt);
    std::fflush(stdout);
    return 0;
}

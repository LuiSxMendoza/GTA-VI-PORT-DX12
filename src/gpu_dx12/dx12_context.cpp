// ============================================================================
//  Mendoza | GTA VI — Native DirectX 12 Context (Agility SDK 1.618.5)
//  Explicitly loads D3D12Core.dll 1.618.5 via D3D12GetInterface ->
//  ID3D12SDKConfiguration1::CreateDeviceFactory(618, <path>, ...),
//  enables DRED & optional ID3D12Debug6/GBV/InfoQueue1, verifies
//  ID3D12Device10 + EnhancedBarriers and creates DIRECT/COMPUTE/COPY queues.
// ============================================================================

#include "dx12_context.h"

#include "diagnostics/renderdoc_bridge.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <vector>

namespace mendoza::gpu {

namespace {

constexpr UINT kAgilitySdkVersion = 618;

bool env_flag_enabled(const char* name, bool default_val) {
    const char* val = std::getenv(name);
    if (!val || val[0] == '\0') return default_val;
    return val[0] == '1' || val[0] == 't' || val[0] == 'T' || val[0] == 'y' || val[0] == 'Y';
}

std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || wstr[0] == L'\0') return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string get_current_module_dir() {
    HMODULE hmod = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(&get_current_module_dir),
                            &hmod) ||
        !hmod) {
        return ".";
    }
    char buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameA(hmod, buf, static_cast<DWORD>(sizeof(buf)));
    if (len == 0 || len >= sizeof(buf)) return ".";
    std::filesystem::path p(buf);
    return p.parent_path().string();
}

std::string get_process_exe_dir() {
    char buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameA(nullptr, buf, static_cast<DWORD>(sizeof(buf)));
    if (len == 0 || len >= sizeof(buf)) return ".";
    std::filesystem::path p(buf);
    return p.parent_path().string();
}

std::string query_file_version_string(const std::wstring& path) {
    using PFN_GetSizeW = DWORD(WINAPI*)(LPCWSTR, LPDWORD);
    using PFN_GetInfoW = BOOL(WINAPI*)(LPCWSTR, DWORD, DWORD, LPVOID);
    using PFN_VerQueryW = BOOL(WINAPI*)(LPCVOID, LPCWSTR, LPVOID*, PUINT);

    HMODULE hver = LoadLibraryA("version.dll");
    if (!hver) return "unknown";
    struct ModuleGuard {
        HMODULE mod;
        ~ModuleGuard() { if (mod) FreeLibrary(mod); }
    } guard{hver};

    auto pGetSize = reinterpret_cast<PFN_GetSizeW>(GetProcAddress(hver, "GetFileVersionInfoSizeW"));
    auto pGetInfo = reinterpret_cast<PFN_GetInfoW>(GetProcAddress(hver, "GetFileVersionInfoW"));
    auto pQuery   = reinterpret_cast<PFN_VerQueryW>(GetProcAddress(hver, "VerQueryValueW"));
    if (!pGetSize || !pGetInfo || !pQuery) return "unknown";

    DWORD handle = 0;
    const DWORD sz = pGetSize(path.c_str(), &handle);
    if (sz == 0) return "unknown";

    std::vector<uint8_t> data(sz);
    if (!pGetInfo(path.c_str(), 0, sz, data.data())) return "unknown";

    VS_FIXEDFILEINFO* ffi = nullptr;
    UINT len = 0;
    if (!pQuery(data.data(), L"\\", reinterpret_cast<LPVOID*>(&ffi), &len) || !ffi) {
        return "unknown";
    }
    const uint32_t major = HIWORD(ffi->dwFileVersionMS);
    const uint32_t minor = LOWORD(ffi->dwFileVersionMS);
    const uint32_t build = HIWORD(ffi->dwFileVersionLS);
    const uint32_t rev   = LOWORD(ffi->dwFileVersionLS);
    return std::to_string(major) + "." + std::to_string(minor) + "." +
           std::to_string(build) + "." + std::to_string(rev);
}

const char* severity_str(D3D12_MESSAGE_SEVERITY sev) {
    switch (sev) {
        case D3D12_MESSAGE_SEVERITY_CORRUPTION: return "CORRUPTION";
        case D3D12_MESSAGE_SEVERITY_ERROR:      return "ERROR";
        case D3D12_MESSAGE_SEVERITY_WARNING:    return "WARNING";
        case D3D12_MESSAGE_SEVERITY_INFO:       return "INFO";
        case D3D12_MESSAGE_SEVERITY_MESSAGE:    return "MESSAGE";
        default:                                return "UNKNOWN";
    }
}

void CALLBACK d3d12_info_callback(D3D12_MESSAGE_CATEGORY category,
                                  D3D12_MESSAGE_SEVERITY severity,
                                  D3D12_MESSAGE_ID id,
                                  LPCSTR description,
                                  void* context) {
    auto* mgr = static_cast<Dx12ContextManager*>(context);
    if (mgr) {
        mgr->on_debug_message(category, severity, id, description ? description : "");
    }
}

template <typename T>
void safe_release(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

} // namespace

Dx12ContextManager& Dx12ContextManager::instance() {
    static Dx12ContextManager inst;
    return inst;
}

void Dx12ContextManager::on_debug_message(D3D12_MESSAGE_CATEGORY category,
                                          D3D12_MESSAGE_SEVERITY severity,
                                          D3D12_MESSAGE_ID id,
                                          const char* description) {
    if (severity == D3D12_MESSAGE_SEVERITY_CORRUPTION ||
        severity == D3D12_MESSAGE_SEVERITY_ERROR) {
        const uint64_t n = debug_errors_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 64 || (n % 100) == 0) {
            spdlog::error("[D3D12-DEBUG][{}] (#{} cat={} id={}) {}",
                          severity_str(severity), n, static_cast<int>(category), static_cast<int>(id),
                          description);
        }
    } else if (severity == D3D12_MESSAGE_SEVERITY_WARNING) {
        const uint64_t n = debug_warnings_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n <= 64 || (n % 50) == 0) {
            spdlog::warn("[D3D12-DEBUG][WARNING] (#{} cat={} id={}) {}",
                         n, static_cast<int>(category), static_cast<int>(id), description);
        }
    }
}

bool Dx12ContextManager::init_agility_factory(bool want_debug, bool want_gbv, bool want_dred) {
    using PFN_D3D12GetInterface = HRESULT(WINAPI*)(REFCLSID, REFIID, void**);

    HMODULE d3d12_mod = LoadLibraryA("d3d12.dll");
    if (!d3d12_mod) {
        spdlog::error("[Dx12Context] Failed to load system d3d12.dll (err={})", GetLastError());
        return false;
    }

    auto pD3D12GetInterface = reinterpret_cast<PFN_D3D12GetInterface>(
        GetProcAddress(d3d12_mod, "D3D12GetInterface"));
    if (!pD3D12GetInterface) {
        spdlog::warn("[Dx12Context] d3d12.dll lacks D3D12GetInterface; falling back to inbox D3D12");
        return false;
    }

    HRESULT hr = pD3D12GetInterface(CLSID_D3D12SDKConfiguration,
                                    IID_PPV_ARGS(&ctx_.sdk_config));
    if (FAILED(hr) || !ctx_.sdk_config) {
        spdlog::warn("[Dx12Context] D3D12GetInterface(ID3D12SDKConfiguration1) failed: 0x{:08X}",
                     static_cast<uint32_t>(hr));
        return false;
    }

    const std::string dll_dir = get_current_module_dir();
    const std::string exe_dir = get_process_exe_dir();

    std::vector<std::string> candidates;
    if (const char* env_path = std::getenv("MENDOZA_AGILITY_SDK_PATH");
        env_path && env_path[0] != '\0') {
        candidates.emplace_back(env_path);
    }

    std::error_code ec;
    const bool same_dir = std::filesystem::equivalent(dll_dir, exe_dir, ec) && !ec;
    if (same_dir) {
        candidates.emplace_back(".\\D3D12\\");
    }
    candidates.emplace_back(dll_dir + "\\D3D12\\");
    candidates.emplace_back(dll_dir + "\\D3D12");
    if (!same_dir) {
        candidates.emplace_back(".\\D3D12\\");
    }

    std::string chosen_path;
    for (const auto& path : candidates) {
        ID3D12DeviceFactory* factory = nullptr;
        hr = ctx_.sdk_config->CreateDeviceFactory(kAgilitySdkVersion,
                                                  path.c_str(),
                                                  IID_PPV_ARGS(&factory));
        if (SUCCEEDED(hr) && factory) {
            ctx_.device_factory = factory;
            ctx_.agility_loaded = true;
            ctx_.agility_sdk_version = kAgilitySdkVersion;
            chosen_path = path;
            spdlog::info("[Dx12Context] ID3D12SDKConfiguration1::CreateDeviceFactory({}, \"{}\") = S_OK",
                         kAgilitySdkVersion, path);
            break;
        }
        spdlog::info("[Dx12Context] CreateDeviceFactory({}, \"{}\") returned 0x{:08X}",
                     kAgilitySdkVersion, path, static_cast<uint32_t>(hr));
    }

    if (!ctx_.device_factory) {
        spdlog::warn("[Dx12Context] Agility SDK {} CreateDeviceFactory did not succeed; using inbox D3D12",
                     kAgilitySdkVersion);
        return false;
    }

    if (want_debug || want_gbv) {
        ID3D12Debug* dbg = nullptr;
        hr = ctx_.device_factory->GetConfigurationInterface(CLSID_D3D12Debug,
                                                            IID_PPV_ARGS(&dbg));
        if (SUCCEEDED(hr) && dbg) {
            dbg->EnableDebugLayer();
            ctx_.debug_layer_enabled = true;

            ID3D12Debug6* dbg6 = nullptr;
            if (SUCCEEDED(dbg->QueryInterface(IID_PPV_ARGS(&dbg6))) && dbg6) {
                dbg6->SetEnableAutoName(TRUE);
                dbg6->SetForceLegacyBarrierValidation(FALSE);
                if (want_gbv) {
                    dbg6->SetEnableGPUBasedValidation(TRUE);
                    ctx_.gbv_enabled = true;
                }
                spdlog::info("[Dx12Context] ID3D12Debug6 enabled via Agility DeviceFactory (GBV={})",
                             ctx_.gbv_enabled ? "ON" : "OFF");
                dbg6->Release();
            } else {
                ID3D12Debug1* dbg1 = nullptr;
                if (want_gbv && SUCCEEDED(dbg->QueryInterface(IID_PPV_ARGS(&dbg1))) && dbg1) {
                    dbg1->SetEnableGPUBasedValidation(TRUE);
                    ctx_.gbv_enabled = true;
                    dbg1->Release();
                }
                spdlog::info("[Dx12Context] ID3D12Debug enabled via Agility DeviceFactory (GBV={})",
                             ctx_.gbv_enabled ? "ON" : "OFF");
            }
            dbg->Release();
        } else {
            spdlog::warn("[Dx12Context] GetConfigurationInterface(CLSID_D3D12Debug) failed: 0x{:08X} (check d3d12SDKLayers.dll in \"{}\")",
                         static_cast<uint32_t>(hr), chosen_path);
        }
    }

    if (want_dred) {
        ID3D12DeviceRemovedExtendedDataSettings1* dred = nullptr;
        hr = ctx_.device_factory->GetConfigurationInterface(
            CLSID_D3D12DeviceRemovedExtendedData, IID_PPV_ARGS(&dred));
        if (SUCCEEDED(hr) && dred) {
            dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            dred->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
            ctx_.dred_enabled = true;
            spdlog::info("[Dx12Context] DRED 1.2 enabled via Agility DeviceFactory (AutoBreadcrumbs=FORCED_ON, PageFault=FORCED_ON, Context=FORCED_ON)");
            dred->Release();
        } else {
            spdlog::warn("[Dx12Context] GetConfigurationInterface(DRED) failed: 0x{:08X}",
                         static_cast<uint32_t>(hr));
        }
    }

    return true;
}

void Dx12ContextManager::inspect_loaded_d3d12core() {
    HMODULE hcore = GetModuleHandleW(L"D3D12Core.dll");
    if (!hcore) {
        ctx_.agility_dll_path = "<not loaded>";
        ctx_.agility_dll_version = "unknown";
        return;
    }
    wchar_t wpath[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(hcore, wpath, static_cast<DWORD>(std::size(wpath)));
    if (len > 0 && len < std::size(wpath)) {
        std::wstring ws(wpath, len);
        ctx_.agility_dll_path = wide_to_utf8(ws.c_str());
        ctx_.agility_dll_version = query_file_version_string(ws);
    }
}

void Dx12ContextManager::install_info_queue_callback() {
    if (!ctx_.device || !ctx_.debug_layer_enabled) return;

    HRESULT hr = ctx_.device->QueryInterface(IID_PPV_ARGS(&ctx_.info_queue1));
    if (SUCCEEDED(hr) && ctx_.info_queue1) {
        hr = ctx_.info_queue1->RegisterMessageCallback(
            &d3d12_info_callback,
            D3D12_MESSAGE_CALLBACK_FLAG_NONE,
            this,
            &ctx_.info_cookie);
        if (SUCCEEDED(hr)) {
            spdlog::info("[Dx12Context] ID3D12InfoQueue1 callback registered (cookie={})",
                         ctx_.info_cookie);
        } else {
            spdlog::warn("[Dx12Context] ID3D12InfoQueue1::RegisterMessageCallback failed: 0x{:08X}",
                         static_cast<uint32_t>(hr));
        }
    }
}

bool Dx12ContextManager::initialize(uint64_t vram_budget_mb) {
    std::lock_guard lock(mutex_);
    if (ctx_.valid) return true;

    ctx_ = Dx12Context{};
    ctx_.vram_budget_mb = vram_budget_mb;

    const bool want_gbv   = env_flag_enabled("MENDOZA_DX12_GBV", false);
    const bool want_debug = env_flag_enabled("MENDOZA_DX12_DEBUG", false) || want_gbv;
    const bool want_dred  = env_flag_enabled("MENDOZA_DRED", true);

    spdlog::info("[Dx12Context] Initializing native DX12 (vram_budget={} MB, debug={}, gbv={}, dred={})",
                 vram_budget_mb, want_debug ? 1 : 0, want_gbv ? 1 : 0, want_dred ? 1 : 0);

    const bool agility_ok = init_agility_factory(want_debug, want_gbv, want_dred);

    if (!agility_ok) {
        if (want_debug) {
            ID3D12Debug* dbg = nullptr;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dbg))) && dbg) {
                dbg->EnableDebugLayer();
                ctx_.debug_layer_enabled = true;
                if (want_gbv) {
                    ID3D12Debug1* dbg1 = nullptr;
                    if (SUCCEEDED(dbg->QueryInterface(IID_PPV_ARGS(&dbg1))) && dbg1) {
                        dbg1->SetEnableGPUBasedValidation(TRUE);
                        ctx_.gbv_enabled = true;
                        dbg1->Release();
                    }
                }
                dbg->Release();
            }
        }
        if (want_dred) {
            ID3D12DeviceRemovedExtendedDataSettings1* dred = nullptr;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dred))) && dred) {
                dred->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dred->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dred->SetBreadcrumbContextEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                ctx_.dred_enabled = true;
                dred->Release();
            }
        }
    }

    UINT dxgi_flags = want_debug ? DXGI_CREATE_FACTORY_DEBUG : 0;
    HRESULT hr = CreateDXGIFactory2(dxgi_flags, IID_PPV_ARGS(&ctx_.factory));
    if (FAILED(hr) && dxgi_flags != 0) {
        hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&ctx_.factory));
    }
    if (FAILED(hr) || !ctx_.factory) {
        spdlog::error("[Dx12Context] CreateDXGIFactory2 failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown_locked();
        return false;
    }

    // Check tearing support
    {
        BOOL tearing = FALSE;
        IDXGIFactory5* factory5 = nullptr;
        if (SUCCEEDED(ctx_.factory->QueryInterface(IID_PPV_ARGS(&factory5))) && factory5) {
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
                                                        &tearing, sizeof(tearing)))) {
                ctx_.allow_tearing = (tearing != FALSE);
            }
            factory5->Release();
        }
    }

    // Pick highest-performance hardware adapter
    for (UINT idx = 0;; ++idx) {
        IDXGIAdapter4* cand = nullptr;
        if (FAILED(ctx_.factory->EnumAdapterByGpuPreference(
                idx, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&cand)))) {
            break;
        }
        DXGI_ADAPTER_DESC3 desc{};
        cand->GetDesc3(&desc);
        if ((desc.Flags & DXGI_ADAPTER_FLAG3_SOFTWARE) != 0) {
            cand->Release();
            continue;
        }
        ctx_.adapter = cand;
        ctx_.adapter_name = wide_to_utf8(desc.Description);
        ctx_.adapter_luid = desc.AdapterLuid;
        ctx_.dedicated_vram_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / (1024ULL * 1024ULL);
        break;
    }

    if (!ctx_.adapter) {
        spdlog::error("[Dx12Context] No hardware DXGI adapter found");
        shutdown_locked();
        return false;
    }

    // Create ID3D12Device10 via Agility DeviceFactory (or fallback D3D12CreateDevice)
    if (ctx_.device_factory) {
        hr = ctx_.device_factory->CreateDevice(ctx_.adapter, D3D_FEATURE_LEVEL_12_1,
                                               IID_PPV_ARGS(&ctx_.device));
    } else {
        hr = D3D12CreateDevice(ctx_.adapter, D3D_FEATURE_LEVEL_12_1,
                               IID_PPV_ARGS(&ctx_.device));
    }
    if (FAILED(hr) || !ctx_.device) {
        spdlog::error("[Dx12Context] CreateDevice(ID3D12Device10) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown_locked();
        return false;
    }

    ctx_.device->SetName(L"Mendoza_ID3D12Device10");
    inspect_loaded_d3d12core();
    install_info_queue_callback();

    // Query feature support
    {
        D3D12_FEATURE_DATA_D3D12_OPTIONS12 opts12{};
        if (SUCCEEDED(ctx_.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS12,
                                                       &opts12, sizeof(opts12)))) {
            ctx_.supports_enhanced_barriers = (opts12.EnhancedBarriersSupported != FALSE);
        }

        D3D12_FEATURE_DATA_SHADER_MODEL sm{D3D_SHADER_MODEL_6_7};
        if (FAILED(ctx_.device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
            sm.HighestShaderModel = D3D_SHADER_MODEL_6_6;
            ctx_.device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
        }
        ctx_.shader_model = static_cast<uint32_t>(sm.HighestShaderModel);
        ctx_.supports_sm_6_6 = (sm.HighestShaderModel >= D3D_SHADER_MODEL_6_6);

        D3D12_FEATURE_DATA_D3D12_OPTIONS7 opts7{};
        if (SUCCEEDED(ctx_.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7,
                                                       &opts7, sizeof(opts7)))) {
            ctx_.mesh_shader_tier = static_cast<uint32_t>(opts7.MeshShaderTier);
            ctx_.supports_mesh_shaders = (opts7.MeshShaderTier >= D3D12_MESH_SHADER_TIER_1);
        }
    }

    // Create 3 native queues: DIRECT, COMPUTE, COPY
    auto create_queue = [&](D3D12_COMMAND_LIST_TYPE type, const wchar_t* name,
                            ID3D12CommandQueue** out_q) -> bool {
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = type;
        qd.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
        qd.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
        qd.NodeMask = 0;
        HRESULT qhr = ctx_.device->CreateCommandQueue(&qd, IID_PPV_ARGS(out_q));
        if (FAILED(qhr) || !*out_q) {
            spdlog::error("[Dx12Context] CreateCommandQueue(type={}) failed: 0x{:08X}",
                          static_cast<int>(type), static_cast<uint32_t>(qhr));
            return false;
        }
        (*out_q)->SetName(name);
        return true;
    };

    if (!create_queue(D3D12_COMMAND_LIST_TYPE_DIRECT,  L"Mendoza_DirectQueue",  &ctx_.direct_queue) ||
        !create_queue(D3D12_COMMAND_LIST_TYPE_COMPUTE, L"Mendoza_ComputeQueue", &ctx_.compute_queue) ||
        !create_queue(D3D12_COMMAND_LIST_TYPE_COPY,    L"Mendoza_CopyQueue",    &ctx_.copy_queue)) {
        shutdown_locked();
        return false;
    }

    hr = ctx_.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&ctx_.idle_fence));
    if (FAILED(hr) || !ctx_.idle_fence) {
        spdlog::error("[Dx12Context] CreateFence(idle) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown_locked();
        return false;
    }
    ctx_.idle_fence->SetName(L"Mendoza_IdleFence");
    ctx_.idle_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ctx_.idle_event) {
        spdlog::error("[Dx12Context] CreateEventW(idle) failed: err={}", GetLastError());
        shutdown_locked();
        return false;
    }

    // Register with RenderDoc if present
    mendoza::diagnostics::rdoc::init_device(ctx_.device);

    ctx_.valid = true;

    spdlog::info(
        "[Dx12Context] Ready | GPU='{}' (VRAM={} MB, budget={} MB) | AgilitySDK={} (loaded={}, D3D12Core='{}' ver={}) | ID3D12Device10=OK | EnhancedBarriers={} | SM=0x{:X} (6.6={}) | MeshShaderTier={} | DRED={} | DebugLayer={} | GBV={} | AllowTearing={}",
        ctx_.adapter_name,
        ctx_.dedicated_vram_mb,
        ctx_.vram_budget_mb,
        ctx_.agility_sdk_version,
        ctx_.agility_loaded ? "YES" : "NO",
        ctx_.agility_dll_path,
        ctx_.agility_dll_version,
        ctx_.supports_enhanced_barriers ? "TRUE" : "FALSE",
        ctx_.shader_model,
        ctx_.supports_sm_6_6 ? "YES" : "NO",
        ctx_.mesh_shader_tier,
        ctx_.dred_enabled ? "ON" : "OFF",
        ctx_.debug_layer_enabled ? "ON" : "OFF",
        ctx_.gbv_enabled ? "ON" : "OFF",
        ctx_.allow_tearing ? "YES" : "NO");

    return true;
}

void Dx12ContextManager::wait_for_gpu_idle() {
    if (!ctx_.valid || !ctx_.idle_fence || !ctx_.idle_event) return;
    if (ctx_.idle_fence->GetCompletedValue() == UINT64_MAX) return;
    ID3D12CommandQueue* queues[3] = { ctx_.direct_queue, ctx_.compute_queue, ctx_.copy_queue };
    for (ID3D12CommandQueue* q : queues) {
        if (!q) continue;
        const uint64_t val = ++ctx_.idle_fence_val;
        if (SUCCEEDED(q->Signal(ctx_.idle_fence, val))) {
            const uint64_t completed = ctx_.idle_fence->GetCompletedValue();
            if (completed == UINT64_MAX) break;
            if (completed < val) {
                if (SUCCEEDED(ctx_.idle_fence->SetEventOnCompletion(val, ctx_.idle_event))) {
                    WaitForSingleObject(ctx_.idle_event, 5000);
                }
            }
        }
    }
}

uint64_t Dx12ContextManager::query_vram_usage_mb() const {
    if (!ctx_.adapter) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(ctx_.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
        return static_cast<uint64_t>(info.CurrentUsage) / (1024ULL * 1024ULL);
    }
    return 0;
}

uint64_t Dx12ContextManager::query_nonlocal_vram_usage_mb() const {
    if (!ctx_.adapter) return 0;
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(ctx_.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &info))) {
        return static_cast<uint64_t>(info.CurrentUsage) / (1024ULL * 1024ULL);
    }
    return 0;
}

static const char* removed_reason_name(HRESULT hr) noexcept {
    switch (static_cast<uint32_t>(hr)) {
    case 0x00000000u: return "S_OK";
    case 0x887A0001u: return "DXGI_ERROR_INVALID_CALL";
    case 0x887A0005u: return "DXGI_ERROR_DEVICE_REMOVED";
    case 0x887A0006u: return "DXGI_ERROR_DEVICE_HUNG";
    case 0x887A0007u: return "DXGI_ERROR_DEVICE_RESET";
    case 0x887A0020u: return "DXGI_ERROR_DRIVER_INTERNAL_ERROR";
    case 0x887A002Bu: return "DXGI_ERROR_ACCESS_DENIED";
    case 0x8007000Eu: return "E_OUTOFMEMORY";
    case 0x80070057u: return "E_INVALIDARG";
    default:          return "UNKNOWN";
    }
}

void Dx12ContextManager::dump_dred_report(HRESULT removed_reason) {
    device_lost_count_.fetch_add(1, std::memory_order_relaxed);
    // R3c.1 Bloque 1: Strictly ONE-SHOT DRED report per session to eliminate console red spam.
    if (dred_reported_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    spdlog::error("[Dx12Context] DXGI_ERROR_DEVICE_REMOVED / DEVICE_LOST detected! reason=0x{:08X} ({})",
                  static_cast<uint32_t>(removed_reason), removed_reason_name(removed_reason));
    if (!ctx_.device) return;

    auto dump_bc_v1 = [](const D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1& bc) -> uint32_t {
        uint32_t node_idx = 0;
        for (const D3D12_AUTO_BREADCRUMB_NODE1* n = bc.pHeadAutoBreadcrumbNode; n; n = n->pNext) {
            const uint32_t last_val = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
            const std::string cmd_name = n->pCommandListDebugNameA
                ? std::string(n->pCommandListDebugNameA)
                : (n->pCommandListDebugNameW ? wide_to_utf8(n->pCommandListDebugNameW) : std::string("<unnamed>"));
            const std::string queue_name = n->pCommandQueueDebugNameA
                ? std::string(n->pCommandQueueDebugNameA)
                : (n->pCommandQueueDebugNameW ? wide_to_utf8(n->pCommandQueueDebugNameW) : std::string("<unnamed>"));
            spdlog::error("[DRED] BreadcrumbNode[{}] cmdlist='{}' queue='{}' count={} completed={} contexts={}",
                          node_idx++, cmd_name, queue_name,
                          n->BreadcrumbCount, last_val, n->BreadcrumbContextsCount);

            if (n->pCommandHistory && n->BreadcrumbCount > 0) {
                const uint32_t begin = (last_val > 4u) ? (last_val - 4u) : 0u;
                const uint32_t end   = (std::min<uint32_t>)(n->BreadcrumbCount, last_val + 4u);
                for (uint32_t idx = begin; idx < end; ++idx) {
                    spdlog::error("[DRED]   op[{}] = {} ({})",
                                  idx, static_cast<uint32_t>(n->pCommandHistory[idx]),
                                  (idx < last_val) ? "done" : (idx == last_val ? "FAULT/NEXT" : "pending"));
                }
            }
            if (n->pBreadcrumbContexts && n->BreadcrumbContextsCount > 0) {
                const uint32_t max_ctx = (std::min<uint32_t>)(n->BreadcrumbContextsCount, 16u);
                for (uint32_t ci = 0; ci < max_ctx; ++ci) {
                    const auto& c = n->pBreadcrumbContexts[ci];
                    spdlog::error("[DRED]   context[{}] idx={} '{}'",
                                  ci, c.BreadcrumbIndex, wide_to_utf8(c.pContextString));
                }
            }
        }
        return node_idx;
    };

    auto dump_bc_v0 = [](const D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT& bc) -> uint32_t {
        uint32_t node_idx = 0;
        for (const D3D12_AUTO_BREADCRUMB_NODE* n = bc.pHeadAutoBreadcrumbNode; n; n = n->pNext) {
            const uint32_t last_val = n->pLastBreadcrumbValue ? *n->pLastBreadcrumbValue : 0;
            const std::string cmd_name = n->pCommandListDebugNameA
                ? std::string(n->pCommandListDebugNameA)
                : (n->pCommandListDebugNameW ? wide_to_utf8(n->pCommandListDebugNameW) : std::string("<unnamed>"));
            const std::string queue_name = n->pCommandQueueDebugNameA
                ? std::string(n->pCommandQueueDebugNameA)
                : (n->pCommandQueueDebugNameW ? wide_to_utf8(n->pCommandQueueDebugNameW) : std::string("<unnamed>"));
            spdlog::error("[DRED-v0] BreadcrumbNode[{}] cmdlist='{}' queue='{}' count={} completed={}",
                          node_idx++, cmd_name, queue_name, n->BreadcrumbCount, last_val);

            if (n->pCommandHistory && n->BreadcrumbCount > 0) {
                const uint32_t begin = (last_val > 4u) ? (last_val - 4u) : 0u;
                const uint32_t end   = (std::min<uint32_t>)(n->BreadcrumbCount, last_val + 4u);
                for (uint32_t idx = begin; idx < end; ++idx) {
                    spdlog::error("[DRED-v0]   op[{}] = {} ({})",
                                  idx, static_cast<uint32_t>(n->pCommandHistory[idx]),
                                  (idx < last_val) ? "done" : (idx == last_val ? "FAULT/NEXT" : "pending"));
                }
            }
        }
        return node_idx;
    };

    bool bc_dumped = false;
    ID3D12DeviceRemovedExtendedData1* dred1 = nullptr;
    const HRESULT qi1_hr = ctx_.device->QueryInterface(IID_PPV_ARGS(&dred1));
    if (SUCCEEDED(qi1_hr) && dred1) {
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT1 bc1{};
        const HRESULT bc1_hr = dred1->GetAutoBreadcrumbsOutput1(&bc1);
        spdlog::error("[DRED] GetAutoBreadcrumbsOutput1 hr=0x{:08X} head={}",
                      static_cast<uint32_t>(bc1_hr),
                      bc1.pHeadAutoBreadcrumbNode ? "non-null" : "null");
        if (SUCCEEDED(bc1_hr) && bc1.pHeadAutoBreadcrumbNode) {
            dump_bc_v1(bc1);
            bc_dumped = true;
        }

        if (!bc_dumped) {
            ID3D12DeviceRemovedExtendedData* dred0 = nullptr;
            const HRESULT qi0_hr = ctx_.device->QueryInterface(IID_PPV_ARGS(&dred0));
            if (SUCCEEDED(qi0_hr) && dred0) {
                D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bc0{};
                const HRESULT bc0_hr = dred0->GetAutoBreadcrumbsOutput(&bc0);
                spdlog::error("[DRED-v0] GetAutoBreadcrumbsOutput hr=0x{:08X} head={}",
                              static_cast<uint32_t>(bc0_hr),
                              bc0.pHeadAutoBreadcrumbNode ? "non-null" : "null");
                if (SUCCEEDED(bc0_hr) && bc0.pHeadAutoBreadcrumbNode) {
                    dump_bc_v0(bc0);
                    bc_dumped = true;
                }
                dred0->Release();
            } else {
                spdlog::warn("[DRED-v0] ID3D12DeviceRemovedExtendedData unavailable hr=0x{:08X}",
                             static_cast<uint32_t>(qi0_hr));
            }
        }

        D3D12_DRED_PAGE_FAULT_OUTPUT1 pf{};
        const HRESULT pf_hr = dred1->GetPageFaultAllocationOutput1(&pf);
        spdlog::error("[DRED] GetPageFaultAllocationOutput1 hr=0x{:08X} PageFaultVA=0x{:016X}",
                      static_cast<uint32_t>(pf_hr), pf.PageFaultVA);
        if (SUCCEEDED(pf_hr)) {
            auto dump_alloc_list = [](const char* label, const D3D12_DRED_ALLOCATION_NODE1* head) {
                uint32_t count = 0;
                for (const auto* a = head; a && count < 16u; a = a->pNext, ++count) {
                    const std::string name = a->ObjectNameA
                        ? std::string(a->ObjectNameA)
                        : (a->ObjectNameW ? wide_to_utf8(a->ObjectNameW) : std::string("<unnamed>"));
                    spdlog::error("[DRED]   {}[{}] type={} obj=0x{:016X} name='{}'",
                                  label, count, static_cast<uint32_t>(a->AllocationType),
                                  reinterpret_cast<uintptr_t>(a->pObject), name);
                }
            };
            dump_alloc_list("ExistingAlloc", pf.pHeadExistingAllocationNode);
            dump_alloc_list("RecentFreedAlloc", pf.pHeadRecentFreedAllocationNode);
        }
        dred1->Release();
    } else {
        spdlog::warn("[Dx12Context] DRED1 interface unavailable on removed device hr=0x{:08X}",
                     static_cast<uint32_t>(qi1_hr));
        ID3D12DeviceRemovedExtendedData* dred0 = nullptr;
        const HRESULT qi0_hr = ctx_.device->QueryInterface(IID_PPV_ARGS(&dred0));
        if (SUCCEEDED(qi0_hr) && dred0) {
            D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT bc0{};
            const HRESULT bc0_hr = dred0->GetAutoBreadcrumbsOutput(&bc0);
            spdlog::error("[DRED-v0] GetAutoBreadcrumbsOutput hr=0x{:08X} head={}",
                          static_cast<uint32_t>(bc0_hr),
                          bc0.pHeadAutoBreadcrumbNode ? "non-null" : "null");
            if (SUCCEEDED(bc0_hr) && bc0.pHeadAutoBreadcrumbNode) {
                dump_bc_v0(bc0);
            }
            dred0->Release();
        }
    }
}

void Dx12ContextManager::shutdown_locked() {
    dred_reported_.store(false, std::memory_order_release);
    if (ctx_.valid) {
        wait_for_gpu_idle();
    }

    if (ctx_.idle_event) {
        CloseHandle(ctx_.idle_event);
        ctx_.idle_event = nullptr;
    }
    safe_release(ctx_.idle_fence);
    safe_release(ctx_.copy_queue);
    safe_release(ctx_.compute_queue);
    safe_release(ctx_.direct_queue);

    if (ctx_.device && ctx_.debug_layer_enabled &&
        env_flag_enabled("MENDOZA_DX12_REPORT_LIVE", true)) {
        ID3D12DebugDevice* debug_dev = nullptr;
        if (SUCCEEDED(ctx_.device->QueryInterface(IID_PPV_ARGS(&debug_dev))) && debug_dev) {
            spdlog::info("[Dx12Context] Running ID3D12DebugDevice::ReportLiveDeviceObjects (SUMMARY | IGNORE_INTERNAL)");
            debug_dev->ReportLiveDeviceObjects(
                D3D12_RLDO_SUMMARY | D3D12_RLDO_IGNORE_INTERNAL);
            debug_dev->Release();
        }
    }

    if (ctx_.info_queue1 && ctx_.info_cookie != 0) {
        ctx_.info_queue1->UnregisterMessageCallback(ctx_.info_cookie);
        ctx_.info_cookie = 0;
    }
    safe_release(ctx_.info_queue1);

    safe_release(ctx_.device);
    safe_release(ctx_.adapter);
    safe_release(ctx_.factory);
    safe_release(ctx_.device_factory);
    safe_release(ctx_.sdk_config);

    spdlog::info("[Dx12Context] Shutdown complete (d3d12_debug_errors={}, warnings={}, device_lost={})",
                 debug_errors_.load(std::memory_order_relaxed),
                 debug_warnings_.load(std::memory_order_relaxed),
                 device_lost_count_.load(std::memory_order_relaxed));

    ctx_ = Dx12Context{};
}

void Dx12ContextManager::shutdown() {
    std::lock_guard lock(mutex_);
    shutdown_locked();
}

} // namespace mendoza::gpu

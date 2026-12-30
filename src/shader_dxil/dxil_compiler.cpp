// ============================================================================
//  Mendoza | GTA VI — In-Process DXC Compiler & DXIL Signer + Disk Cache (M3)
// ============================================================================

#include "dxil_compiler.h"

#include "gpu_dx12/dx12_detile_shader.h"

#include <spdlog/spdlog.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <psapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <vector>

namespace mendoza::shader {

namespace {

using namespace mendoza::gpu::detile_detail;

// R2c/R3: Concurrency control preserving RAM headroom while unlocking multi-core DXC.
//   - Medium/heavy shaders (is_mega_shader && HLSL < 320 KB): up to 6 concurrent DXC compiles
//     using independent thread_local IDxcCompiler3 instances (leaves CPU/RAM headroom for PresentX/DWM).
//   - Giant shaders (HLSL >= 320 KB): default 1 concurrent compile in live gameplay (Mode B),
//     raised dynamically during Mode A loading screen / offline precompiler (with physical + RSS RAM guard).
constexpr uint32_t kMaxConcurrentHeavyDxc = 6u;
constexpr size_t   kGiantHlslBytes        = 320u * 1024u;
constexpr uint64_t kGiantRamGuardBytes    = 4096ULL * 1024ULL * 1024ULL; // keep >= 4 GB free host RAM
constexpr uint64_t kGiantRssHardBytes     = 14336ULL * 1024ULL * 1024ULL; // throttle to 1 slot above 14 GB RSS/priv
constexpr uint64_t kGiantRssSoftBytes     = 11776ULL * 1024ULL * 1024ULL; // throttle to 2 slots above 11.5 GB RSS/priv
std::mutex              g_heavy_sem_mtx;
std::condition_variable g_heavy_sem_cv;
uint32_t                g_heavy_active = 0u;
std::mutex              g_giant_sem_mtx;
std::condition_variable g_giant_sem_cv;
uint32_t                g_giant_active    = 0u;
uint32_t                g_giant_max_slots = 1u;
std::mutex              g_init_mtx;

uint32_t effective_giant_limit_locked() noexcept {
    uint32_t limit = g_giant_max_slots;
    if (limit <= 1u) return 1u;
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (K32GetProcessMemoryInfo(GetCurrentProcess(),
                                reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc),
                                sizeof(pmc))) {
        const uint64_t max_proc = (std::max)(static_cast<uint64_t>(pmc.PrivateUsage),
                                             static_cast<uint64_t>(pmc.WorkingSetSize));
        if (max_proc >= kGiantRssHardBytes) {
            return 1u;
        }
        if (max_proc >= kGiantRssSoftBytes) {
            limit = (std::min)(limit, 2u);
        }
    }
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        if (ms.ullAvailPhys < kGiantRamGuardBytes) {
            return 1u;
        }
        if (ms.ullAvailPhys < (kGiantRamGuardBytes + 3072ULL * 1024ULL * 1024ULL)) {
            limit = (std::min)(limit, 2u);
        }
    }
    return limit;
}

struct GiantDxcPermit {
    bool acquired = false;
    bool try_acquire() {
        std::lock_guard<std::mutex> lk(g_giant_sem_mtx);
        if (g_giant_active >= effective_giant_limit_locked()) {
            return false;
        }
        ++g_giant_active;
        acquired = true;
        return true;
    }
    void acquire() {
        std::unique_lock<std::mutex> lk(g_giant_sem_mtx);
        for (;;) {
            if (g_giant_active < effective_giant_limit_locked()) {
                ++g_giant_active;
                acquired = true;
                return;
            }
            g_giant_sem_cv.wait_for(lk, std::chrono::milliseconds(150));
        }
    }
    ~GiantDxcPermit() {
        if (!acquired) return;
        {
            std::lock_guard<std::mutex> lk(g_giant_sem_mtx);
            if (g_giant_active > 0u) --g_giant_active;
        }
        g_giant_sem_cv.notify_all();
    }
};

struct HeavyDxcPermit {
    bool acquired = false;
    void acquire() {
        std::unique_lock<std::mutex> lk(g_heavy_sem_mtx);
        g_heavy_sem_cv.wait(lk, [] { return g_heavy_active < kMaxConcurrentHeavyDxc; });
        ++g_heavy_active;
        acquired = true;
    }
    ~HeavyDxcPermit() {
        if (!acquired) return;
        {
            std::lock_guard<std::mutex> lk(g_heavy_sem_mtx);
            if (g_heavy_active > 0u) --g_heavy_active;
        }
        g_heavy_sem_cv.notify_one();
    }
};

struct ThreadLocalDxc {
    IDxcCompiler3Lite* compiler  = nullptr;
    IDxcValidatorLite* validator = nullptr;
    HMODULE            bound_dxc = nullptr;
    HMODULE            bound_val = nullptr;

    ~ThreadLocalDxc() {
        release();
    }

    void release() {
        if (compiler)  { compiler->Release();  compiler  = nullptr; }
        if (validator) { validator->Release(); validator = nullptr; }
        bound_dxc = nullptr;
        bound_val = nullptr;
    }

    bool ensure(HMODULE dxc_mod, HMODULE dxil_mod) {
        if (bound_dxc != dxc_mod || bound_val != dxil_mod) {
            release();
        }
        if (!compiler && dxc_mod) {
            auto create_inst = reinterpret_cast<DxcCreateInstanceFn>(
                GetProcAddress(dxc_mod, "DxcCreateInstance"));
            if (!create_inst) return false;
            HRESULT hr = create_inst(kClsidDxcCompiler, kIidDxcCompiler3,
                                     reinterpret_cast<void**>(&compiler));
            if (FAILED(hr) || !compiler) {
                compiler = nullptr;
                return false;
            }
            bound_dxc = dxc_mod;
        }
        if (!validator && dxil_mod) {
            auto val_create = reinterpret_cast<DxcCreateInstanceFn>(
                GetProcAddress(dxil_mod, "DxcCreateInstance"));
            if (val_create) {
                HRESULT hr = val_create(kClsidDxcValidator, kIidDxcValidator,
                                        reinterpret_cast<void**>(&validator));
                if (FAILED(hr)) {
                    validator = nullptr;
                }
            }
            bound_val = dxil_mod;
        }
        return compiler != nullptr;
    }
};

thread_local ThreadLocalDxc g_tls_dxc;

std::filesystem::path get_module_dir() {
    HMODULE hm = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&get_module_dir),
            &hm)) {
        return std::filesystem::current_path();
    }
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(hm, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0) return std::filesystem::current_path();
    return std::filesystem::path(buf).parent_path();
}

std::vector<std::filesystem::path> build_dxc_dirs() {
    std::vector<std::filesystem::path> dirs;
    auto push_unique = [&](const std::filesystem::path& p) {
        if (p.empty()) return;
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) return;
        for (const auto& d : dirs) {
            if (d == p) return;
        }
        dirs.push_back(p);
    };

    wchar_t env_buf[1024]{};
    if (GetEnvironmentVariableW(L"MENDOZA_DXC_DIR", env_buf, static_cast<DWORD>(std::size(env_buf))) > 0) {
        push_unique(std::filesystem::path(env_buf));
    }

    const auto mod_dir = get_module_dir();
    push_unique(mod_dir / L"dxc");
    push_unique(mod_dir);
    push_unique(mod_dir.parent_path() / L"dxc");
    push_unique(mod_dir.parent_path().parent_path() / L"dxc");

    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec) {
        push_unique(cwd / L"dxc");
        push_unique(cwd);
    }
    return dirs;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

} // namespace

DxilCompiler& DxilCompiler::instance() {
    static DxilCompiler inst;
    return inst;
}

bool DxilCompiler::verify_signed_dxil(const std::vector<uint8_t>& blob) {
    if (blob.size() < 64u) return false;
    if (blob[0] != 'D' || blob[1] != 'X' || blob[2] != 'B' || blob[3] != 'C') return false;
    for (size_t i = 4u; i < 20u; ++i) {
        if (blob[i] != 0u) return true;
    }
    return false;
}

bool DxilCompiler::load_dxc_libraries() {
    if (dxcompiler_mod_) return true;

    const auto dirs = build_dxc_dirs();
    for (const auto& dir : dirs) {
        std::error_code ec;
        const auto dxc_path  = dir / L"dxcompiler.dll";
        const auto dxil_path = dir / L"dxil.dll";
        if (!std::filesystem::exists(dxc_path, ec) || !std::filesystem::exists(dxil_path, ec)) {
            continue;
        }
        HMODULE h_dxil = LoadLibraryExW(dxil_path.c_str(), nullptr,
                                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        HMODULE h_dxc  = LoadLibraryExW(dxc_path.c_str(), nullptr,
                                        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (h_dxc) {
            dxil_mod_       = h_dxil;
            dxcompiler_mod_ = h_dxc;
            dxc_source_dir_ = dir.string();
            return true;
        }
        if (h_dxil) FreeLibrary(h_dxil);
    }

    HMODULE h_dxil = LoadLibraryW(L"dxil.dll");
    HMODULE h_dxc  = LoadLibraryW(L"dxcompiler.dll");
    if (h_dxc) {
        dxil_mod_       = h_dxil;
        dxcompiler_mod_ = h_dxc;
        dxc_source_dir_ = "system_search";
        return true;
    }
    if (h_dxil) FreeLibrary(h_dxil);
    return false;
}

bool is_desc_diag_enabled() noexcept {
    static const bool enabled = []() {
        char buf[16]{};
        const DWORD n = GetEnvironmentVariableA("MENDOZA_DX12_DESC_DIAG", buf, sizeof(buf));
        return n > 0 && buf[0] == '1';
    }();
    return enabled;
}

uint32_t current_lifter_abi_hash() noexcept {
    return is_desc_diag_enabled() ? (kLifterAbiHash ^ 0x80000000u) : kLifterAbiHash;
}

uint32_t current_lifter_abi_hash_for_profile(const std::string& target_profile) noexcept {
    uint32_t base = kLifterAbiHash;
    if (target_profile.rfind("vs_", 0) == 0 ||
        target_profile.rfind("ps_", 0) == 0 ||
        target_profile.rfind("gs_", 0) == 0) {
        base = kLifterAbiHashVsPsGs;
    } else if (target_profile.rfind("ms_", 0) == 0) {
        base = kLifterAbiHashMs;
    } else if (target_profile.rfind("cs_", 0) == 0) {
        base = kLifterAbiHashCs;
    }
    return is_desc_diag_enabled() ? (base ^ 0x80000000u) : base;
}

bool DxilCompiler::initialize(const std::filesystem::path& cache_dir) {
    std::lock_guard<std::mutex> lk(g_init_mtx);
    if (initialized_) return true;

    cache_dir_ = cache_dir.empty() ? (get_module_dir() / "cache" / "dxil") : cache_dir;
    std::error_code ec;
    std::filesystem::create_directories(cache_dir_, ec);

    if (!load_dxc_libraries()) {
        spdlog::error("[DxilCompiler] Could not load dxcompiler.dll + dxil.dll from ./dxc/ or MENDOZA_DXC_DIR");
        return false;
    }

    initialized_ = true;
    spdlog::info("[DxilCompiler] Initialized (dxc_dir='{}', cache='{}', abi=0x{:08X}, desc_diag={}, dxil_signer={})",
                 dxc_source_dir_, cache_dir_.string(), current_lifter_abi_hash(),
                 is_desc_diag_enabled() ? 1 : 0, dxil_mod_ != nullptr);
    return true;
}

void DxilCompiler::shutdown() {
    std::lock_guard<std::mutex> lk(g_init_mtx);
    g_tls_dxc.release();
    if (dxcompiler_mod_) {
        FreeLibrary(static_cast<HMODULE>(dxcompiler_mod_));
        dxcompiler_mod_ = nullptr;
    }
    if (dxil_mod_) {
        FreeLibrary(static_cast<HMODULE>(dxil_mod_));
        dxil_mod_ = nullptr;
    }
    initialized_ = false;
}

std::filesystem::path DxilCompiler::make_cache_path(const std::string& target_profile,
                                                    uint64_t shader_hash) const {
    char fname[96]{};
    std::snprintf(fname, sizeof(fname), "%s_%016llx_%08x.dxil",
                  target_profile.c_str(),
                  static_cast<unsigned long long>(shader_hash),
                  current_lifter_abi_hash_for_profile(target_profile));
    return cache_dir_ / fname;
}

bool DxilCompiler::try_load_cached(const std::string& target_profile,
                                   uint64_t shader_hash,
                                   std::vector<uint8_t>& out_dxil) const {
    if (!initialized_ || shader_hash == 0u) return false;
    const auto path = make_cache_path(target_profile, shader_hash);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) return false;

    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) return false;
    const auto sz = ifs.tellg();
    if (sz < 64 || sz > (16 * 1024 * 1024)) return false;

    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    ifs.seekg(0);
    if (!ifs.read(reinterpret_cast<char*>(buf.data()), sz)) return false;
    if (!verify_signed_dxil(buf)) return false;

    out_dxil = std::move(buf);
    return true;
}

void DxilCompiler::set_max_concurrent_giants(uint32_t max_slots) noexcept {
    const uint32_t clamped = std::clamp(max_slots, 1u, 12u);
    {
        std::lock_guard<std::mutex> lk(g_giant_sem_mtx);
        g_giant_max_slots = clamped;
    }
    g_giant_sem_cv.notify_all();
}

bool DxilCompiler::compile(const DxilCompileRequest& req, DxilCompileResult& out) {
    out = DxilCompileResult{};
    if (!initialized_) {
        out.error_msg = "DxilCompiler not initialized";
        return false;
    }

    if (!req.bypass_cache && req.shader_hash != 0u) {
        if (try_load_cached(req.target_profile, req.shader_hash, out.dxil)) {
            out.ok         = true;
            out.from_cache = true;
            out.is_signed  = true;
            return true;
        }
    }

    HeavyDxcPermit heavy_permit;
    GiantDxcPermit giant_permit;
    if (req.hlsl_source.size() >= kGiantHlslBytes) {
        if (req.allow_giant_wait) {
            giant_permit.acquire();
        } else if (!giant_permit.try_acquire()) {
            out.giant_busy = true;
            out.error_msg  = "Giant DXC slot busy (deferred to dedicated giant worker)";
            return false;
        }
    } else if (req.is_mega_shader) {
        heavy_permit.acquire();
    }

    if (!g_tls_dxc.ensure(static_cast<HMODULE>(dxcompiler_mod_),
                          static_cast<HMODULE>(dxil_mod_))) {
        out.error_msg = "Failed to acquire thread-local IDxcCompiler3";
        return false;
    }

    const std::wstring w_src   = utf8_to_wide(req.source_name.empty() ? "mendoza.hlsl" : req.source_name);
    const std::wstring w_entry = utf8_to_wide(req.entry_point.empty() ? "main" : req.entry_point);
    const std::wstring w_prof  = utf8_to_wide(req.target_profile);

    const bool is_mesh_profile    = (req.target_profile == "ms_6_6");
    const bool is_compute_profile = (req.target_profile == "cs_6_6");
    // Mega-CS (>= 384 KB HLSL, e.g. >= 8 KB..159 KB ISA -> 400 KB..7.8 MB HLSL) stay on -Od
    // even under --o3 to prevent massive local-stack SASS bloat and GPU hangs while keeping
    // small/medium CS (such as Compute Culling cs_884b5f1452b1f80e, 286 KB HLSL) on -O3.
    const bool is_giant_compute   = is_compute_profile && (req.hlsl_source.size() >= 384u * 1024u);
    const bool use_o3 = is_mesh_profile ||
                        (!is_giant_compute && (req.offline_o3 || is_compute_profile));
    const bool use_od = !use_o3 && (is_giant_compute || req.is_mega_shader || req.hlsl_source.size() >= 48u * 1024u);
    LPCWSTR args[] = {
        w_src.c_str(),
        L"-E", w_entry.c_str(),
        L"-T", w_prof.c_str(),
        use_o3 ? L"-O3" : (use_od ? L"-Od" : L"-O1"),
        L"-enable-16bit-types",
        L"-HV", L"2021",
        L"-Wno-ignored-attributes",
    };

    DxcBufferLite src_buf{};
    src_buf.Ptr      = req.hlsl_source.data();
    src_buf.Size     = req.hlsl_source.size();
    src_buf.Encoding = kDxcCpUtf8;

    IDxcResultLite* result = nullptr;
    HRESULT hr = g_tls_dxc.compiler->Compile(
        &src_buf, args, static_cast<UINT32>(std::size(args)),
        nullptr, kIidDxcResult, reinterpret_cast<void**>(&result));
    if (FAILED(hr) || !result) {
        out.error_msg = "IDxcCompiler3::Compile returned HRESULT failure";
        return false;
    }

    HRESULT status = E_FAIL;
    result->GetStatus(&status);
    if (FAILED(status)) {
        IDxcBlobEncodingLite* errs = nullptr;
        if (SUCCEEDED(result->GetErrorBuffer(&errs)) && errs) {
            out.error_msg.assign(static_cast<const char*>(errs->GetBufferPointer()),
                                 errs->GetBufferSize());
            errs->Release();
        } else {
            out.error_msg = "DXC compilation failed without diagnostic text";
        }
        result->Release();
        return false;
    }

    IDxcBlobLite* obj_blob = nullptr;
    hr = result->GetOutput(kDxcOutObject, kIidDxcBlob, reinterpret_cast<void**>(&obj_blob), nullptr);
    if (FAILED(hr) || !obj_blob || !obj_blob->GetBufferPointer() || obj_blob->GetBufferSize() < 64u) {
        if (obj_blob) obj_blob->Release();
        result->Release();
        out.error_msg = "DXC produced empty DXIL object";
        return false;
    }

    // Only run explicit dxil.dll validation/signing if DXC::Compile did not already
    // validate & sign the DXBC container (avoids paying full O(N^2) DXIL validation twice).
    bool already_signed = false;
    if (obj_blob->GetBufferSize() >= 64u) {
        const auto* bp = static_cast<const uint8_t*>(obj_blob->GetBufferPointer());
        if (bp[0] == 'D' && bp[1] == 'X' && bp[2] == 'B' && bp[3] == 'C') {
            for (size_t i = 4u; i < 20u; ++i) {
                if (bp[i] != 0u) { already_signed = true; break; }
            }
        }
    }
    if (!already_signed && g_tls_dxc.validator) {
        IDxcOperationResultLite* val_res = nullptr;
        HRESULT vhr = g_tls_dxc.validator->Validate(obj_blob, kDxcValInPlaceEdit, &val_res);
        if (SUCCEEDED(vhr) && val_res) {
            HRESULT vstatus = E_FAIL;
            val_res->GetStatus(&vstatus);
            if (FAILED(vstatus)) {
                IDxcBlobEncodingLite* verr = nullptr;
                if (SUCCEEDED(val_res->GetErrorBuffer(&verr)) && verr) {
                    out.error_msg.assign(static_cast<const char*>(verr->GetBufferPointer()),
                                         verr->GetBufferSize());
                    verr->Release();
                }
                val_res->Release();
                obj_blob->Release();
                result->Release();
                return false;
            }
            val_res->Release();
        }
    }

    out.dxil.resize(obj_blob->GetBufferSize());
    std::memcpy(out.dxil.data(), obj_blob->GetBufferPointer(), out.dxil.size());
    out.is_signed = verify_signed_dxil(out.dxil);
    out.ok        = out.is_signed;

    obj_blob->Release();
    result->Release();

    if (!out.is_signed) {
        out.error_msg = "DXIL container lacks valid dxil.dll signature";
        return false;
    }

    if (!req.bypass_cache && req.shader_hash != 0u) {
        const auto final_path = make_cache_path(req.target_profile, req.shader_hash);
        const auto tmp_path   = final_path.string() + ".tmp." + std::to_string(GetCurrentThreadId());
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (ofs) {
            ofs.write(reinterpret_cast<const char*>(out.dxil.data()),
                      static_cast<std::streamsize>(out.dxil.size()));
            ofs.close();
            std::error_code ec;
            std::filesystem::rename(tmp_path, final_path, ec);
            if (ec) {
                std::filesystem::remove(tmp_path, ec);
            }
        }
    }
    return true;
}

} // namespace mendoza::shader

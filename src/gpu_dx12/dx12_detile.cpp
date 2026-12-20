// ============================================================================
//  Mendoza | GTA VI — GPU Detiling Pipeline (SW_4KB_S -> Linear via CS 6.6)
//  In-process HLSL -> DXIL compilation & signing via dynamically loaded
//  dxcompiler.dll + dxil.dll, persistent cache in cache/dxil/, Upload Ring
//  input (no OpenExistingHeapFromAddress), and DebugLayer+GBV clean execution.
// ============================================================================

#include "dx12_detile.h"

#include "dx12_context.h"
#include "dx12_detile_shader.h"
#include "dx12_memory.h"
#include "dx12_resource_tracker.h"
#include "scarlett_texture_layout.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace mendoza::gpu {

namespace {

using namespace detile_detail;

uint64_t fnv1a_64_str(const char* s, size_t n, uint32_t abi) {
    uint64_t h = 14695981039346656037ULL ^ abi;
    for (size_t i = 0; i < n; ++i) {
        h ^= static_cast<uint8_t>(s[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

bool has_valid_signed_dxbc_header(const std::vector<uint8_t>& blob) {
    if (blob.size() < 64) return false;
    if (blob[0] != 'D' || blob[1] != 'X' || blob[2] != 'B' || blob[3] != 'C') return false;
    bool non_zero_sig = false;
    for (size_t i = 4; i < 20; ++i) {
        if (blob[i] != 0) {
            non_zero_sig = true;
            break;
        }
    }
    return non_zero_sig;
}

std::filesystem::path get_current_module_dir() {
    HMODULE hm = nullptr;
    if (!GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&get_current_module_dir),
            &hm)) {
        return std::filesystem::current_path();
    }
    wchar_t buf[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(hm, buf, static_cast<DWORD>(std::size(buf)));
    if (len == 0) return std::filesystem::current_path();
    return std::filesystem::path(buf).parent_path();
}

std::vector<std::filesystem::path> build_dxc_search_dirs() {
    std::vector<std::filesystem::path> dirs;
    auto push_unique = [&](const std::filesystem::path& p) {
        if (p.empty()) return;
        std::error_code ec;
        if (!std::filesystem::exists(p, ec)) return;
        for (const auto& existing : dirs) {
            if (existing == p) return;
        }
        dirs.push_back(p);
    };

    // 1. Explicit env override MENDOZA_DXC_DIR
    wchar_t env_buf[1024]{};
    if (GetEnvironmentVariableW(L"MENDOZA_DXC_DIR", env_buf, static_cast<DWORD>(std::size(env_buf))) > 0) {
        push_unique(std::filesystem::path(env_buf));
    }

    // 2. Relative to mendoza_gtavi.dll and current working directory
    const auto mod_dir = get_current_module_dir();
    push_unique(mod_dir / L"dxc");
    push_unique(mod_dir);
    push_unique(mod_dir / L"D3D12");

    std::error_code ec;
    const auto cwd = std::filesystem::current_path(ec);
    if (!ec) {
        push_unique(cwd / L"dxc");
        push_unique(cwd);
        push_unique(cwd / L"D3D12");
    }

    // 3. Directories listed in PATH
    const DWORD path_len = GetEnvironmentVariableW(L"PATH", nullptr, 0);
    if (path_len > 1) {
        std::wstring path_var(path_len, L'\0');
        GetEnvironmentVariableW(L"PATH", path_var.data(), path_len);
        size_t start = 0;
        while (start < path_var.size()) {
            size_t end = path_var.find(L';', start);
            if (end == std::wstring::npos) end = path_var.size();
            std::wstring item = path_var.substr(start, end - start);
            while (!item.empty() && (item.back() == L'\0' || item.back() == L' ' || item.back() == L'"')) {
                item.pop_back();
            }
            while (!item.empty() && (item.front() == L' ' || item.front() == L'"')) {
                item.erase(item.begin());
            }
            if (!item.empty()) {
                push_unique(std::filesystem::path(item));
            }
            start = end + 1;
        }
    }
    return dirs;
}

void get_sw4kbs_tile_dims(uint32_t bpe, uint32_t& out_tw, uint32_t& out_th) {
    switch (bpe) {
        case 1:  out_tw = 64; out_th = 64; break;
        case 2:  out_tw = 64; out_th = 32; break;
        case 4:  out_tw = 32; out_th = 32; break;
        case 8:  out_tw = 32; out_th = 16; break;
        case 16: out_tw = 16; out_th = 16; break;
        default: out_tw = 32; out_th = 32; break;
    }
}

uint32_t align_up_detile_u32(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

} // namespace

Dx12DetilePipeline& Dx12DetilePipeline::instance() {
    static Dx12DetilePipeline inst;
    return inst;
}

bool Dx12DetilePipeline::load_dxc_libraries() {
    if (dxcompiler_mod_) return true;

    const auto search_dirs = build_dxc_search_dirs();

    // Pass 1: prefer a matched pair (dxcompiler.dll + dxil.dll in the same directory)
    for (const auto& dir : search_dirs) {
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
            dxil_mod_ = h_dxil;
            dxcompiler_mod_ = h_dxc;
            dxc_source_dir_ = dir.string();
            return true;
        }
        if (h_dxil) FreeLibrary(h_dxil);
    }

    // Pass 2: fallback to standard search order for dxcompiler.dll
    dxil_mod_ = LoadLibraryW(L"dxil.dll");
    dxcompiler_mod_ = LoadLibraryW(L"dxcompiler.dll");
    if (dxcompiler_mod_) {
        dxc_source_dir_ = "system_search";
        return true;
    }
    return false;
}

bool Dx12DetilePipeline::compile_or_load_dxil(std::vector<uint8_t>& out_dxil,
                                              bool& out_cached,
                                              bool& out_signed) {
    out_dxil.clear();
    out_cached = false;
    out_signed = false;

    const uint64_t hash = fnv1a_64_str(kDetileSw4kbSHlsl, sizeof(kDetileSw4kbSHlsl) - 1,
                                       kDetileShaderAbiVersion);
    char fname[64]{};
    std::snprintf(fname, sizeof(fname), "detile_sw4kbs_%016llx.dxil",
                  static_cast<unsigned long long>(hash));

    const std::filesystem::path self_dir = get_current_module_dir();
    const std::filesystem::path cache_dir = self_dir.empty()
        ? (std::filesystem::path("cache") / "dxil")
        : (self_dir / "cache" / "dxil");
    const std::filesystem::path cache_file = cache_dir / fname;

    // 1. Try persistent cache/dxil/
    {
        std::error_code ec;
        if (std::filesystem::exists(cache_file, ec)) {
            std::ifstream ifs(cache_file, std::ios::binary | std::ios::ate);
            if (ifs) {
                const auto sz = ifs.tellg();
                if (sz >= 64 && sz < (4 * 1024 * 1024)) {
                    std::vector<uint8_t> cached(static_cast<size_t>(sz));
                    ifs.seekg(0);
                    if (ifs.read(reinterpret_cast<char*>(cached.data()), sz) &&
                        has_valid_signed_dxbc_header(cached)) {
                        out_dxil = std::move(cached);
                        out_cached = true;
                        out_signed = true;
                        return true;
                    }
                }
            }
        }
    }

    // 2. Compile in-process with dxcompiler.dll (IDxcCompiler3) + sign via dxil.dll
    if (!load_dxc_libraries()) {
        spdlog::error("[Dx12Detile] Could not locate dxcompiler.dll/dxil.dll (set MENDOZA_DXC_DIR or place pair in ./dxc/)");
        return false;
    }

    auto create_inst = reinterpret_cast<DxcCreateInstanceFn>(
        GetProcAddress(dxcompiler_mod_, "DxcCreateInstance"));
    if (!create_inst) {
        spdlog::error("[Dx12Detile] DxcCreateInstance export missing in dxcompiler.dll");
        return false;
    }

    IDxcCompiler3Lite* compiler = nullptr;
    HRESULT hr = create_inst(kClsidDxcCompiler, kIidDxcCompiler3, reinterpret_cast<void**>(&compiler));
    if (FAILED(hr) || !compiler) {
        spdlog::error("[Dx12Detile] DxcCreateInstance(CLSID_DxcCompiler) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        return false;
    }

    DxcBufferLite src{};
    src.Ptr = kDetileSw4kbSHlsl;
    src.Size = sizeof(kDetileSw4kbSHlsl) - 1;
    src.Encoding = kDxcCpUtf8;

    LPCWSTR args[] = {
        L"detile_sw4kbs.hlsl",
        L"-E", L"main",
        L"-T", L"cs_6_6",
        L"-O3",
        L"-HV", L"2021",
    };

    IDxcResultLite* result = nullptr;
    hr = compiler->Compile(&src, args, static_cast<UINT32>(std::size(args)),
                           nullptr, kIidDxcResult, reinterpret_cast<void**>(&result));
    if (FAILED(hr) || !result) {
        spdlog::error("[Dx12Detile] IDxcCompiler3::Compile failed: 0x{:08X}", static_cast<uint32_t>(hr));
        compiler->Release();
        return false;
    }

    HRESULT compile_status = E_FAIL;
    result->GetStatus(&compile_status);
    if (FAILED(compile_status)) {
        IDxcBlobEncodingLite* errs = nullptr;
        if (SUCCEEDED(result->GetErrorBuffer(&errs)) && errs) {
            std::string msg(static_cast<const char*>(errs->GetBufferPointer()), errs->GetBufferSize());
            spdlog::error("[Dx12Detile] HLSL cs_6_6 compile error (hr=0x{:08X}): {}",
                          static_cast<uint32_t>(compile_status), msg);
            errs->Release();
        }
        result->Release();
        compiler->Release();
        return false;
    }

    IDxcBlobLite* obj_blob = nullptr;
    hr = result->GetOutput(kDxcOutObject, kIidDxcBlob, reinterpret_cast<void**>(&obj_blob), nullptr);
    if (FAILED(hr) || !obj_blob || !obj_blob->GetBufferPointer() || obj_blob->GetBufferSize() < 64) {
        spdlog::error("[Dx12Detile] DXC returned empty DXIL object (hr=0x{:08X})", static_cast<uint32_t>(hr));
        if (obj_blob) obj_blob->Release();
        result->Release();
        compiler->Release();
        return false;
    }

    // Explicit validation/signing via dxil.dll if loaded
    if (dxil_mod_) {
        auto val_create = reinterpret_cast<DxcCreateInstanceFn>(
            GetProcAddress(dxil_mod_, "DxcCreateInstance"));
        if (val_create) {
            IDxcValidatorLite* validator = nullptr;
            if (SUCCEEDED(val_create(kClsidDxcValidator, kIidDxcValidator,
                                     reinterpret_cast<void**>(&validator))) && validator) {
                IDxcOperationResultLite* val_res = nullptr;
                HRESULT vhr = validator->Validate(obj_blob, kDxcValInPlaceEdit, &val_res);
                if (SUCCEEDED(vhr) && val_res) {
                    HRESULT vstatus = E_FAIL;
                    val_res->GetStatus(&vstatus);
                    if (FAILED(vstatus)) {
                        IDxcBlobEncodingLite* verr = nullptr;
                        if (SUCCEEDED(val_res->GetErrorBuffer(&verr)) && verr) {
                            std::string msg(static_cast<const char*>(verr->GetBufferPointer()),
                                            verr->GetBufferSize());
                            spdlog::warn("[Dx12Detile] IDxcValidator status=0x{:08X}: {}",
                                         static_cast<uint32_t>(vstatus), msg);
                            verr->Release();
                        }
                    }
                    val_res->Release();
                }
                validator->Release();
            }
        }
    }

    out_dxil.resize(obj_blob->GetBufferSize());
    std::memcpy(out_dxil.data(), obj_blob->GetBufferPointer(), out_dxil.size());
    out_signed = has_valid_signed_dxbc_header(out_dxil);

    obj_blob->Release();
    result->Release();
    compiler->Release();

    // Persist signed DXIL in cache/dxil/
    if (out_signed) {
        std::error_code ec;
        std::filesystem::create_directories(cache_dir, ec);
        std::ofstream ofs(cache_file, std::ios::binary | std::ios::trunc);
        if (ofs) {
            ofs.write(reinterpret_cast<const char*>(out_dxil.data()),
                      static_cast<std::streamsize>(out_dxil.size()));
        }
    }
    return true;
}

bool Dx12DetilePipeline::create_pipeline_objects(const std::vector<uint8_t>& dxil) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return false;

    D3D12_ROOT_PARAMETER1 params[3]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0; // b0
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = sizeof(DetileRootConstants) / 4u;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[1].Descriptor.ShaderRegister = 0; // t0
    params[1].Descriptor.RegisterSpace = 0;
    params[1].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].Descriptor.ShaderRegister = 0; // u0
    params[2].Descriptor.RegisterSpace = 0;
    params[2].Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
    params[2].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    rs_desc.Desc_1_1.NumParameters = 3;
    rs_desc.Desc_1_1.pParameters = params;
    rs_desc.Desc_1_1.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ID3DBlob* sig_blob = nullptr;
    ID3DBlob* err_blob = nullptr;
    HRESULT hr = D3D12SerializeVersionedRootSignature(&rs_desc, &sig_blob, &err_blob);
    if (err_blob) err_blob->Release();
    if (FAILED(hr) || !sig_blob) {
        spdlog::error("[Dx12Detile] D3D12SerializeVersionedRootSignature failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        return false;
    }

    hr = ctx.device->CreateRootSignature(0, sig_blob->GetBufferPointer(),
                                         sig_blob->GetBufferSize(), IID_PPV_ARGS(&root_sig_));
    sig_blob->Release();
    if (FAILED(hr) || !root_sig_) {
        spdlog::error("[Dx12Detile] CreateRootSignature failed: 0x{:08X}", static_cast<uint32_t>(hr));
        return false;
    }

    D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = root_sig_;
    pso_desc.CS.pShaderBytecode = dxil.data();
    pso_desc.CS.BytecodeLength = dxil.size();

    hr = ctx.device->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso_));
    if (FAILED(hr) || !pso_) {
        spdlog::error("[Dx12Detile] DXIL smoke-test: CreateComputePipelineState FAILED (hr=0x{:08X}, bytes={}, signed={})",
                      static_cast<uint32_t>(hr), dxil.size(), dxil_signed_);
        return false;
    }

    hr = ctx.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&cmd_alloc_));
    if (FAILED(hr) || !cmd_alloc_) return false;

    hr = ctx.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, cmd_alloc_, pso_,
                                       IID_PPV_ARGS(&cmd_list_));
    if (FAILED(hr) || !cmd_list_) return false;
    cmd_list_->Close();

    hr = ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (FAILED(hr) || !fence_) return false;
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return fence_event_ != nullptr;
}

bool Dx12DetilePipeline::ensure_scratch_uav_locked(size_t required_bytes) {
    const size_t clamped = (std::max<size_t>)(required_bytes, 65536u);
    if (clamped > (16ULL * 1024ULL * 1024ULL)) {
        return false;
    }
    if (scratch_uav_ && scratch_uav_sz_ >= clamped) {
        return true;
    }
    if (scratch_uav_) {
        scratch_uav_->Release();
        scratch_uav_ = nullptr;
        scratch_uav_sz_ = 0;
    }

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return false;

    const size_t alloc_sz = (clamped + 65535u) & ~size_t(65535u);
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Alignment = 0;
    rd.Width = alloc_sz;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc = {1, 0};
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    rd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

    HRESULT hr = ctx.device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_PPV_ARGS(&scratch_uav_));
    if (FAILED(hr) || !scratch_uav_) {
        return false;
    }
    scratch_uav_sz_ = alloc_sz;
    return true;
}

bool Dx12DetilePipeline::submit_and_wait_locked() {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.direct_queue || !cmd_list_ || !fence_ || !fence_event_) return false;

    ID3D12CommandList* lists[] = {cmd_list_};
    ctx.direct_queue->ExecuteCommandLists(1, lists);
    const uint64_t signal_val = ++fence_value_;
    HRESULT hr = ctx.direct_queue->Signal(fence_, signal_val);
    if (FAILED(hr)) return false;

    if (fence_->GetCompletedValue() < signal_val) {
        hr = fence_->SetEventOnCompletion(signal_val, fence_event_);
        if (FAILED(hr)) return false;
        WaitForSingleObject(fence_event_, 2000);
    }
    return fence_->GetCompletedValue() >= signal_val;
}

bool Dx12DetilePipeline::run_smoke_dispatch() {
    auto& mem = Dx12MemoryManager::instance();
    if (!ensure_scratch_uav_locked(4096u)) {
        return false;
    }

    Dx12UploadSlice slice = mem.allocate_upload(4096u, 256u);
    if (!slice.cpu_ptr || !slice.resource) return false;
    std::memset(slice.cpu_ptr, 0xA5, 4096u);

    if (FAILED(cmd_alloc_->Reset())) return false;
    if (FAILED(cmd_list_->Reset(cmd_alloc_, pso_))) return false;

    D3D12_RESOURCE_BARRIER to_uav{};
    to_uav.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_uav.Transition.pResource = scratch_uav_;
    to_uav.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    to_uav.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    to_uav.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmd_list_->ResourceBarrier(1, &to_uav);

    DetileRootConstants rc{};
    rc.width_elems   = 16u;
    rc.height_elems  = 16u;
    rc.bpe           = 16u;
    rc.dst_row_pitch = 256u; // 16 * 16 = 256 B aligned
    rc.src_offset    = 0u;
    rc.dst_offset    = 0u;
    rc.tiles_x       = 1u;
    rc.tile_w        = 16u;
    rc.tile_h        = 16u;
    rc.is_linear     = 0u;
    rc.src_size      = 4096u;
    rc.dst_size      = 4096u;
    rc.src_row_pitch = 0u;

    cmd_list_->SetComputeRootSignature(root_sig_);
    cmd_list_->SetComputeRoot32BitConstants(0, sizeof(rc) / 4u, &rc, 0);
    cmd_list_->SetComputeRootShaderResourceView(1, slice.gpu_va);
    cmd_list_->SetComputeRootUnorderedAccessView(2, scratch_uav_->GetGPUVirtualAddress());
    cmd_list_->Dispatch(2, 2, 1);

    D3D12_RESOURCE_BARRIER to_common = to_uav;
    to_common.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    to_common.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    cmd_list_->ResourceBarrier(1, &to_common);

    if (FAILED(cmd_list_->Close())) return false;
    const bool ok = submit_and_wait_locked();
    Dx12MemoryManager::instance().signal_upload_fence();
    if (ok) {
        dispatches_total_.fetch_add(1, std::memory_order_relaxed);
        bytes_detiled_.fetch_add(4096u, std::memory_order_relaxed);
    }
    return ok;
}

bool Dx12DetilePipeline::initialize() {
    std::lock_guard lk(mtx_);
    if (ready_.load(std::memory_order_relaxed)) return true;

    std::vector<uint8_t> dxil;
    if (!compile_or_load_dxil(dxil, dxil_cached_, dxil_signed_)) {
        return false;
    }
    dxil_bytes_ = static_cast<uint32_t>(dxil.size());

    if (!create_pipeline_objects(dxil)) {
        return false;
    }

    smoke_ok_ = run_smoke_dispatch();
    ready_.store(true, std::memory_order_release);

    spdlog::info(
        "[Dx12Detile] DXIL smoke-test: CreateComputePipelineState = S_OK "
        "(target=cs_6_6, dxil_bytes={}, signed={}, cached={}, smoke_dispatch={}, dxc_dir='{}')",
        dxil_bytes_, dxil_signed_, dxil_cached_, smoke_ok_,
        dxc_source_dir_.empty() ? "cache/dxil" : dxc_source_dir_);
    return true;
}

void Dx12DetilePipeline::shutdown() {
    std::lock_guard lk(mtx_);
    ready_.store(false, std::memory_order_release);

    if (scratch_uav_) { scratch_uav_->Release(); scratch_uav_ = nullptr; scratch_uav_sz_ = 0; }
    if (cmd_list_)    { cmd_list_->Release();    cmd_list_ = nullptr; }
    if (cmd_alloc_)   { cmd_alloc_->Release();   cmd_alloc_ = nullptr; }
    if (pso_)         { pso_->Release();         pso_ = nullptr; }
    if (root_sig_)    { root_sig_->Release();    root_sig_ = nullptr; }
    if (fence_)       { fence_->Release();       fence_ = nullptr; }
    if (fence_event_) { CloseHandle(fence_event_); fence_event_ = nullptr; }
    if (dxcompiler_mod_) { FreeLibrary(dxcompiler_mod_); dxcompiler_mod_ = nullptr; }
    if (dxil_mod_)       { FreeLibrary(dxil_mod_);       dxil_mod_ = nullptr; }
}

bool Dx12DetilePipeline::detile_to_native_texture(ID3D12Resource* dst_texture,
                                                  D3D12_RESOURCE_STATES current_state,
                                                  const DetileSubresourceDesc& desc) {
    if (!ready_.load(std::memory_order_acquire) || !dst_texture || !desc.src_data || desc.src_bytes == 0) {
        return false;
    }
    if (desc.src_bytes > (16ULL * 1024ULL * 1024ULL)) {
        return false;
    }

    // Reject multi-plane depth-stencil formats and resolve typeless formats for PlacedFootprint
    DXGI_FORMAT copy_fmt = desc.format;
    switch (copy_fmt) {
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_D16_UNORM:
            return false;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     copy_fmt = DXGI_FORMAT_R8G8B8A8_UNORM; break;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     copy_fmt = DXGI_FORMAT_B8G8R8A8_UNORM; break;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: copy_fmt = DXGI_FORMAT_R16G16B16A16_FLOAT; break;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: copy_fmt = DXGI_FORMAT_R32G32B32A32_FLOAT; break;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  copy_fmt = DXGI_FORMAT_R10G10B10A2_UNORM; break;
        case DXGI_FORMAT_R16G16_TYPELESS:       copy_fmt = DXGI_FORMAT_R16G16_FLOAT; break;
        case DXGI_FORMAT_R32G32_TYPELESS:       copy_fmt = DXGI_FORMAT_R32G32_FLOAT; break;
        case DXGI_FORMAT_R32_TYPELESS:          copy_fmt = DXGI_FORMAT_R32_FLOAT; break;
        case DXGI_FORMAT_R16_TYPELESS:          copy_fmt = DXGI_FORMAT_R16_UNORM; break;
        case DXGI_FORMAT_R8G8_TYPELESS:         copy_fmt = DXGI_FORMAT_R8G8_UNORM; break;
        case DXGI_FORMAT_R8_TYPELESS:           copy_fmt = DXGI_FORMAT_R8_UNORM; break;
        case DXGI_FORMAT_BC1_TYPELESS:          copy_fmt = DXGI_FORMAT_BC1_UNORM; break;
        case DXGI_FORMAT_BC2_TYPELESS:          copy_fmt = DXGI_FORMAT_BC2_UNORM; break;
        case DXGI_FORMAT_BC3_TYPELESS:          copy_fmt = DXGI_FORMAT_BC3_UNORM; break;
        case DXGI_FORMAT_BC4_TYPELESS:          copy_fmt = DXGI_FORMAT_BC4_UNORM; break;
        case DXGI_FORMAT_BC5_TYPELESS:          copy_fmt = DXGI_FORMAT_BC5_UNORM; break;
        case DXGI_FORMAT_BC6H_TYPELESS:         copy_fmt = DXGI_FORMAT_BC6H_UF16; break;
        case DXGI_FORMAT_BC7_TYPELESS:          copy_fmt = DXGI_FORMAT_BC7_UNORM; break;
        default: break;
    }

    const auto fi = get_scarlett_format_info(copy_fmt);
    const uint32_t bpe = fi.bytes_per_element;
    if (!(bpe == 1u || bpe == 2u || bpe == 4u || bpe == 8u || bpe == 16u)) {
        return false;
    }

    const uint32_t w_elems = (std::max<uint32_t>)(1u, (desc.width_pixels + fi.block_dim - 1u) / fi.block_dim);
    const uint32_t h_elems = (std::max<uint32_t>)(1u, (desc.height_pixels + fi.block_dim - 1u) / fi.block_dim);
    const uint32_t dst_row_pitch = align_up_detile_u32(w_elems * bpe, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    const size_t dst_bytes = static_cast<size_t>(dst_row_pitch) * h_elems;

    uint32_t tw = 32u, th = 32u;
    get_sw4kbs_tile_dims(bpe, tw, th);
    const uint32_t tiles_x = (w_elems + tw - 1u) / tw;

    std::lock_guard lk(mtx_);
    if (!ensure_scratch_uav_locked(dst_bytes)) return false;

    const size_t upload_sz = (desc.src_bytes + 255u) & ~size_t(255u);
    Dx12UploadSlice slice = Dx12MemoryManager::instance().allocate_upload(upload_sz, 256u);
    if (!slice.cpu_ptr || !slice.resource) return false;
    std::memcpy(slice.cpu_ptr, desc.src_data, desc.src_bytes);

    if (FAILED(cmd_alloc_->Reset())) return false;
    if (FAILED(cmd_list_->Reset(cmd_alloc_, pso_))) return false;

    D3D12_RESOURCE_BARRIER b0{};
    b0.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b0.Transition.pResource = scratch_uav_;
    b0.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b0.Transition.StateBefore = D3D12_RESOURCE_STATE_COMMON;
    b0.Transition.StateAfter = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    cmd_list_->ResourceBarrier(1, &b0);

    DetileRootConstants rc{};
    rc.width_elems   = w_elems;
    rc.height_elems  = h_elems;
    rc.bpe           = bpe;
    rc.dst_row_pitch = dst_row_pitch;
    rc.src_offset    = 0u;
    rc.dst_offset    = 0u;
    rc.tiles_x       = tiles_x;
    rc.tile_w        = tw;
    rc.tile_h        = th;
    rc.is_linear     = desc.is_linear ? 1u : 0u;
    rc.src_size      = static_cast<uint32_t>(upload_sz);
    rc.dst_size      = static_cast<uint32_t>(scratch_uav_sz_);
    rc.src_row_pitch = desc.src_row_pitch;

    uint32_t dispatch_w = w_elems;
    if (bpe == 2u) dispatch_w = (w_elems + 1u) / 2u;
    if (bpe == 1u) dispatch_w = (w_elems + 3u) / 4u;
    const uint32_t gx = (dispatch_w + 7u) / 8u;
    const uint32_t gy = (h_elems + 7u) / 8u;

    cmd_list_->SetComputeRootSignature(root_sig_);
    cmd_list_->SetComputeRoot32BitConstants(0, sizeof(rc) / 4u, &rc, 0);
    cmd_list_->SetComputeRootShaderResourceView(1, slice.gpu_va);
    cmd_list_->SetComputeRootUnorderedAccessView(2, scratch_uav_->GetGPUVirtualAddress());
    cmd_list_->Dispatch((std::max<uint32_t>)(1u, gx), (std::max<uint32_t>)(1u, gy), 1u);

    D3D12_RESOURCE_BARRIER post[2]{};
    uint32_t post_cnt = 0;
    post[post_cnt].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    post[post_cnt].Transition.pResource = scratch_uav_;
    post[post_cnt].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    post[post_cnt].Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    post[post_cnt].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
    ++post_cnt;

    if (current_state != D3D12_RESOURCE_STATE_COPY_DEST) {
        post[post_cnt].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        post[post_cnt].Transition.pResource = dst_texture;
        post[post_cnt].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        post[post_cnt].Transition.StateBefore = current_state;
        post[post_cnt].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        ++post_cnt;
    }
    cmd_list_->ResourceBarrier(post_cnt, post);

    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = dst_texture;
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst_loc.SubresourceIndex = desc.subresource;

    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = scratch_uav_;
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src_loc.PlacedFootprint.Offset = 0;
    src_loc.PlacedFootprint.Footprint.Format = copy_fmt;
    src_loc.PlacedFootprint.Footprint.Width = (std::max<uint32_t>)(fi.block_dim, desc.width_pixels);
    src_loc.PlacedFootprint.Footprint.Height = (std::max<uint32_t>)(fi.block_dim, desc.height_pixels);
    src_loc.PlacedFootprint.Footprint.Depth = 1;
    src_loc.PlacedFootprint.Footprint.RowPitch = dst_row_pitch;

    cmd_list_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    D3D12_RESOURCE_BARRIER restore[2]{};
    uint32_t restore_cnt = 0;
    restore[restore_cnt].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    restore[restore_cnt].Transition.pResource = scratch_uav_;
    restore[restore_cnt].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    restore[restore_cnt].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
    restore[restore_cnt].Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
    ++restore_cnt;

    if (current_state != D3D12_RESOURCE_STATE_COPY_DEST) {
        restore[restore_cnt].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        restore[restore_cnt].Transition.pResource = dst_texture;
        restore[restore_cnt].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        restore[restore_cnt].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        restore[restore_cnt].Transition.StateAfter = current_state;
        ++restore_cnt;
    }
    cmd_list_->ResourceBarrier(restore_cnt, restore);

    if (FAILED(cmd_list_->Close())) return false;
    const bool ok = submit_and_wait_locked();
    Dx12MemoryManager::instance().signal_upload_fence();
    if (ok) {
        dispatches_total_.fetch_add(1, std::memory_order_relaxed);
        bytes_detiled_.fetch_add(desc.src_bytes, std::memory_order_relaxed);
    }
    return ok;
}

void Dx12DetilePipeline::on_xg_subresource_upload(uint64_t texture_base_va,
                                                  uint32_t width_pixels,
                                                  uint32_t height_pixels,
                                                  DXGI_FORMAT format,
                                                  uint32_t subresource,
                                                  bool is_tiled_4kb_s,
                                                  const void* src_data,
                                                  size_t src_bytes,
                                                  uint32_t src_row_pitch) {
    xg_hooks_seen_.fetch_add(1, std::memory_order_relaxed);
    if (!ready_.load(std::memory_order_acquire) || !texture_base_va || !src_data || src_bytes == 0) {
        return;
    }

    ID3D12Resource* native_tex = Dx12ResourceTracker::instance().acquire_native_resource(
        texture_base_va, D3D12_RESOURCE_STATE_COMMON, /*allow_promote=*/false);
    if (!native_tex) {
        return;
    }

    const D3D12_RESOURCE_DESC rd = native_tex->GetDesc();
    if (rd.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D &&
        subresource < static_cast<uint32_t>(rd.MipLevels) * rd.DepthOrArraySize) {
        DetileSubresourceDesc d{};
        d.width_pixels = width_pixels;
        d.height_pixels = height_pixels;
        d.format = (format != DXGI_FORMAT_UNKNOWN) ? format : rd.Format;
        d.subresource = subresource;
        d.is_linear = !is_tiled_4kb_s;
        d.src_row_pitch = d.is_linear ? src_row_pitch : 0u;
        d.src_data = src_data;
        d.src_bytes = src_bytes;
        if (detile_to_native_texture(native_tex, D3D12_RESOURCE_STATE_COMMON, d)) {
            xg_dispatches_gpu_.fetch_add(1, std::memory_order_relaxed);
            Dx12ResourceTracker::instance().clear_dirty_flag(texture_base_va);
        }
    }
    native_tex->Release();
}

void Dx12DetilePipeline::on_dstorage_texture_write(uint64_t dst_va,
                                                   size_t bytes,
                                                   uint32_t swizzle_mode,
                                                   uint32_t /*bcpack_mode*/) {
    dstorage_dirty_seen_.fetch_add(1, std::memory_order_relaxed);
    if (dst_va != 0 && bytes > 0) {
        Dx12ResourceTracker::instance().notify_range_cpu_write(dst_va, bytes, swizzle_mode != 0u);
    }
}

DetileStats Dx12DetilePipeline::stats() const {
    DetileStats s{};
    s.initialized = ready_.load(std::memory_order_acquire);
    s.dxil_cached = dxil_cached_;
    s.dxil_signed = dxil_signed_;
    s.smoke_dispatch_ok = smoke_ok_;
    s.dxil_bytes = dxil_bytes_;
    s.dispatches_total = dispatches_total_.load(std::memory_order_relaxed);
    s.bytes_detiled = bytes_detiled_.load(std::memory_order_relaxed);
    s.xg_hooks_seen = xg_hooks_seen_.load(std::memory_order_relaxed);
    s.xg_dispatches_gpu = xg_dispatches_gpu_.load(std::memory_order_relaxed);
    s.dstorage_dirty_seen = dstorage_dirty_seen_.load(std::memory_order_relaxed);
    return s;
}

} // namespace mendoza::gpu

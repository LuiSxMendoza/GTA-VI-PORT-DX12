// ============================================================================
//  Mendoza | GTA VI — Unified PresentX Pipeline (Bink2 4K YUV + ImGui DX12)
// ============================================================================

#include "dx12_bink_overlay.h"

#include "d3d12_device_dx12.h"
#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_framedump.h"
#include "dx12_memory.h"
#include "dx12_pipeline.h"
#include "dx12_pso_shared.h"
#include "dx12_precompile_ui.h"
#include "dx12_resource_tracker.h"
#include "dx12_stage_inspector.h"
#include "dx12_swapchain.h"
#include "audio/bink_video_bridge.h"
#include "audio/xaudio2_shim.h"
#include "diagnostics/renderdoc_bridge.h"
#include "input/input_bridge.h"
#include "os_vfs/virtual_fs.h"
#include "os_vfs/xgameruntime_shim.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_sdl3.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>

namespace mendoza::gpu {

namespace {
BinkOverlayMode bink_overlay_mode_from_env_impl();
} // namespace

const char* bink_overlay_mode_name(BinkOverlayMode m) noexcept {
    switch (m) {
        case BinkOverlayMode::ForceOff: return "ForceOff";
        case BinkOverlayMode::ForceOn:  return "ForceOn";
        default:                        return "Auto";
    }
}

BinkOverlayMode bink_overlay_mode_from_env() noexcept {
    return bink_overlay_mode_from_env_impl();
}

bool bink_overlay_replacing_swapchain() noexcept {
    return Dx12BinkOverlay::instance().bink_replacing();
}

void Dx12BinkOverlay::cycle_bink_mode() {
    const uint8_t cur = bink_mode_.load(std::memory_order_relaxed);
    const uint8_t nxt = static_cast<uint8_t>((static_cast<unsigned>(cur) + 1u) % 3u);
    bink_mode_.store(nxt, std::memory_order_relaxed);
    spdlog::info("[Dx12BinkOverlay] BinkOverlayMode -> {}",
                 bink_overlay_mode_name(static_cast<BinkOverlayMode>(nxt)));
}

namespace {

template <typename T>
void safe_release(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

uint32_t align_up_u32(uint32_t v, uint32_t a) {
    return (v + a - 1u) & ~(a - 1u);
}

uint64_t align_up_u64(uint64_t v, uint64_t a) {
    return (v + a - 1ULL) & ~(a - 1ULL);
}

bool env_flag(const char* name, bool def_val) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return def_val;
    return v[0] == '1' || v[0] == 't' || v[0] == 'T' || v[0] == 'y' || v[0] == 'Y';
}

BinkOverlayMode bink_overlay_mode_from_env_impl() {
    const char* v = std::getenv("MENDOZA_BINK_OVERLAY_MODE");
    if (!v || v[0] == '\0') return BinkOverlayMode::Auto;
    if (v[0] == 'o' || v[0] == 'O') {
        return (v[1] == 'f' || v[1] == 'F') ? BinkOverlayMode::ForceOff : BinkOverlayMode::ForceOn;
    }
    return BinkOverlayMode::Auto;
}

// Separate SEH helper with no C++ unwind objects in scope
bool seh_copy_plane_rows(uint8_t* dst, uint32_t dst_pitch,
                         const void* src, uint32_t src_pitch,
                         uint32_t width, uint32_t height) {
    if (!dst || !src || width == 0 || height == 0 || src_pitch < width || dst_pitch < width) {
        return false;
    }
    __try {
        const auto* s = static_cast<const uint8_t*>(src);
        for (uint32_t y = 0; y < height; ++y) {
            std::memcpy(dst + static_cast<size_t>(y) * dst_pitch,
                        s + static_cast<size_t>(y) * src_pitch,
                        width);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static const char* kBinkHlslSource = R"(
cbuffer BinkParams : register(b0) {
    float4 uv_scale_offset; // xy = scale, zw = offset
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = uv;
    return o;
}

Texture2D<float> texY  : register(t0);
Texture2D<float> texCr : register(t1);
Texture2D<float> texCb : register(t2);
SamplerState sampLinear : register(s0);

float4 PSMain(VSOut input) : SV_Target {
    float2 uv = input.uv * uv_scale_offset.xy + uv_scale_offset.zw;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) {
        return float4(0.0, 0.0, 0.0, 1.0);
    }
    float y_raw  = texY.Sample(sampLinear, uv);
    float cr_raw = texCr.Sample(sampLinear, uv);
    float cb_raw = texCb.Sample(sampLinear, uv);

    // BT.709 limited-range YCbCr -> RGB
    float y  = (y_raw - (16.0 / 255.0)) * (255.0 / 219.0);
    float cr = (cr_raw - (128.0 / 255.0)) * (255.0 / 224.0);
    float cb = (cb_raw - (128.0 / 255.0)) * (255.0 / 224.0);

    float r = saturate(y + 1.5748 * cr);
    float g = saturate(y - 0.1873 * cb - 0.4681 * cr);
    float b = saturate(y + 1.8556 * cb);
    return float4(r, g, b, 1.0);
}
)";

static const char* kGuestBlitPsSource = R"(
cbuffer BlitParams : register(b0) { float4 uv_scale_offset; };
struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
Texture2D<float4> texGuest : register(t0);
SamplerState sampLinear : register(s0);
float4 PSMain(VSOut input) : SV_Target {
    float2 uv = input.uv * uv_scale_offset.xy + uv_scale_offset.zw;
    if (uv.x < 0.0 || uv.x > 1.0 || uv.y < 0.0 || uv.y > 1.0) return float4(0.0, 0.0, 0.0, 1.0);
    float4 c = texGuest.Sample(sampLinear, uv);
    return float4(c.rgb, 1.0);
}
)";

void imgui_alloc_srv_cb(ImGui_ImplDX12_InitInfo* info,
                        D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                        D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
    auto* self = static_cast<Dx12BinkOverlay*>(info ? info->UserData : nullptr);
    if (self) self->alloc_imgui_srv(out_cpu, out_gpu);
}

void imgui_free_srv_cb(ImGui_ImplDX12_InitInfo* info,
                       D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                       D3D12_GPU_DESCRIPTOR_HANDLE gpu) {
    auto* self = static_cast<Dx12BinkOverlay*>(info ? info->UserData : nullptr);
    if (self) self->free_imgui_srv(cpu, gpu);
}

} // namespace

Dx12BinkOverlay& Dx12BinkOverlay::instance() {
    static Dx12BinkOverlay inst;
    return inst;
}

void Dx12BinkOverlay::alloc_imgui_srv(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu,
                                      D3D12_GPU_DESCRIPTOR_HANDLE* out_gpu) {
    std::lock_guard lk(srv_mtx_);
    for (uint32_t i = kImGuiSrvBase; i < kSrvHeapSize; ++i) {
        if (!srv_used_[i]) {
            srv_used_[i] = true;
            auto cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
            auto gpu = srv_heap_->GetGPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(i) * srv_stride_;
            gpu.ptr += static_cast<UINT64>(i) * srv_stride_;
            if (out_cpu) *out_cpu = cpu;
            if (out_gpu) *out_gpu = gpu;
            return;
        }
    }
    spdlog::error("[Dx12BinkOverlay] ImGui SRV pool exhausted (cap={})", kSrvHeapSize - kImGuiSrvBase);
    if (out_cpu) out_cpu->ptr = 0;
    if (out_gpu) out_gpu->ptr = 0;
}

void Dx12BinkOverlay::free_imgui_srv(D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                     D3D12_GPU_DESCRIPTOR_HANDLE /*gpu*/) {
    if (!srv_heap_ || srv_stride_ == 0) return;
    std::lock_guard lk(srv_mtx_);
    const SIZE_T base = srv_heap_->GetCPUDescriptorHandleForHeapStart().ptr;
    if (cpu.ptr >= base) {
        const size_t idx = (cpu.ptr - base) / srv_stride_;
        if (idx >= kImGuiSrvBase && idx < kSrvHeapSize) {
            srv_used_[idx] = false;
        }
    }
}

bool Dx12BinkOverlay::create_bink_pipeline() {
    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();

    // Load d3dcompiler_47.dll dynamically (inbox Windows 10/11)
    using PFN_D3DCompile = HRESULT(WINAPI*)(LPCVOID, SIZE_T, LPCSTR, const void*, void*,
                                            LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
    HMODULE hcomp = LoadLibraryA("d3dcompiler_47.dll");
    if (!hcomp) {
        spdlog::error("[Dx12BinkOverlay] Failed to load d3dcompiler_47.dll (err={})", GetLastError());
        return false;
    }
    struct CompilerGuard {
        HMODULE mod;
        ~CompilerGuard() { if (mod) FreeLibrary(mod); }
    } comp_guard{hcomp};
    auto pCompile = reinterpret_cast<PFN_D3DCompile>(GetProcAddress(hcomp, "D3DCompile"));
    if (!pCompile) {
        spdlog::error("[Dx12BinkOverlay] D3DCompile missing in d3dcompiler_47.dll");
        return false;
    }

    ID3DBlob* vs_blob = nullptr;
    ID3DBlob* ps_blob = nullptr;
    ID3DBlob* err_blob = nullptr;
    const size_t src_len = std::strlen(kBinkHlslSource);

    HRESULT hr = pCompile(kBinkHlslSource, src_len, "bink_yuv.hlsl", nullptr, nullptr,
                          "VSMain", "vs_5_0", 0, 0, &vs_blob, &err_blob);
    if (FAILED(hr) || !vs_blob) {
        spdlog::error("[Dx12BinkOverlay] Bink VS compile failed: 0x{:08X} {}",
                      static_cast<uint32_t>(hr),
                      err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "");
        safe_release(err_blob);
        return false;
    }
    safe_release(err_blob);

    hr = pCompile(kBinkHlslSource, src_len, "bink_yuv.hlsl", nullptr, nullptr,
                  "PSMain", "ps_5_0", 0, 0, &ps_blob, &err_blob);
    if (FAILED(hr) || !ps_blob) {
        spdlog::error("[Dx12BinkOverlay] Bink PS compile failed: 0x{:08X} {}",
                      static_cast<uint32_t>(hr),
                      err_blob ? static_cast<const char*>(err_blob->GetBufferPointer()) : "");
        safe_release(err_blob);
        safe_release(vs_blob);
        return false;
    }
    safe_release(err_blob);

    // Root Signature: param0 = 4 root constants (b0), param1 = SRV table (t0..t2), static sampler s0
    D3D12_DESCRIPTOR_RANGE srv_range{};
    srv_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_range.NumDescriptors = 3;
    srv_range.BaseShaderRegister = 0;
    srv_range.RegisterSpace = 0;
    srv_range.OffsetInDescriptorsFromTableStart = 0;

    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants.ShaderRegister = 0;
    params[0].Constants.RegisterSpace = 0;
    params[0].Constants.Num32BitValues = 4;
    params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable.NumDescriptorRanges = 1;
    params[1].DescriptorTable.pDescriptorRanges = &srv_range;
    params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    samp.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    samp.MaxLOD = D3D12_FLOAT32_MAX;
    samp.ShaderRegister = 0;
    samp.RegisterSpace = 0;
    samp.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

    D3D12_ROOT_SIGNATURE_DESC rs_desc{};
    rs_desc.NumParameters = 2;
    rs_desc.pParameters = params;
    rs_desc.NumStaticSamplers = 1;
    rs_desc.pStaticSamplers = &samp;
    rs_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ID3DBlob* rs_blob = nullptr;
    hr = D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &err_blob);
    if (FAILED(hr) || !rs_blob) {
        spdlog::error("[Dx12BinkOverlay] SerializeRootSignature failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        safe_release(err_blob);
        safe_release(vs_blob);
        safe_release(ps_blob);
        return false;
    }
    safe_release(err_blob);

    hr = ctx.device->CreateRootSignature(0, rs_blob->GetBufferPointer(),
                                         rs_blob->GetBufferSize(), IID_PPV_ARGS(&bink_rs_));
    safe_release(rs_blob);
    if (FAILED(hr) || !bink_rs_) {
        spdlog::error("[Dx12BinkOverlay] CreateRootSignature failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        safe_release(vs_blob);
        safe_release(ps_blob);
        return false;
    }
    bink_rs_->SetName(L"Mendoza_BinkYuvRootSig");

    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_desc{};
    pso_desc.pRootSignature = bink_rs_;
    pso_desc.VS = { vs_blob->GetBufferPointer(), vs_blob->GetBufferSize() };
    pso_desc.PS = { ps_blob->GetBufferPointer(), ps_blob->GetBufferSize() };

    D3D12_BLEND_DESC blend{};
    blend.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_desc.BlendState = blend;
    pso_desc.SampleMask = UINT_MAX;

    D3D12_RASTERIZER_DESC rast{};
    rast.FillMode = D3D12_FILL_MODE_SOLID;
    rast.CullMode = D3D12_CULL_MODE_NONE;
    rast.DepthClipEnable = FALSE;
    pso_desc.RasterizerState = rast;

    pso_desc.DepthStencilState.DepthEnable = FALSE;
    pso_desc.DepthStencilState.StencilEnable = FALSE;
    pso_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_desc.NumRenderTargets = 1;
    pso_desc.RTVFormats[0] = Dx12Swapchain::instance().format();
    pso_desc.SampleDesc.Count = 1;

    hr = ctx.device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&bink_pso_));
    safe_release(ps_blob);
    if (FAILED(hr) || !bink_pso_) {
        spdlog::error("[Dx12BinkOverlay] CreateGraphicsPipelineState(Bink) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        safe_release(vs_blob);
        return false;
    }
    bink_pso_->SetName(L"Mendoza_BinkYuvPso");

    // Guest PresentX RGBA blit pipeline (reuses vs_blob + 1 SRV table t0)
    ID3DBlob* g_ps_blob = nullptr;
    hr = pCompile(kGuestBlitPsSource, std::strlen(kGuestBlitPsSource), "guest_blit.hlsl",
                  nullptr, nullptr, "PSMain", "ps_5_0", 0, 0, &g_ps_blob, &err_blob);
    safe_release(err_blob);
    if (SUCCEEDED(hr) && g_ps_blob) {
        srv_range.NumDescriptors = 1;
        ID3DBlob* g_rs_blob = nullptr;
        if (SUCCEEDED(D3D12SerializeRootSignature(&rs_desc, D3D_ROOT_SIGNATURE_VERSION_1, &g_rs_blob, &err_blob)) && g_rs_blob) {
            if (SUCCEEDED(ctx.device->CreateRootSignature(0, g_rs_blob->GetBufferPointer(),
                                                          g_rs_blob->GetBufferSize(), IID_PPV_ARGS(&guest_blit_rs_))) && guest_blit_rs_) {
                guest_blit_rs_->SetName(L"Mendoza_GuestBlitRootSig");
                pso_desc.pRootSignature = guest_blit_rs_;
                pso_desc.PS = { g_ps_blob->GetBufferPointer(), g_ps_blob->GetBufferSize() };
                if (SUCCEEDED(ctx.device->CreateGraphicsPipelineState(&pso_desc, IID_PPV_ARGS(&guest_blit_pso_))) && guest_blit_pso_) {
                    guest_blit_pso_->SetName(L"Mendoza_GuestBlitPso");
                }
            }
            safe_release(g_rs_blob);
        }
        safe_release(err_blob);
        safe_release(g_ps_blob);
    }
    safe_release(vs_blob);
    return true;
}

bool Dx12BinkOverlay::initialize() {
    if (initialized_) return true;

    auto& sc = Dx12Swapchain::instance();
    if (!sc.is_valid()) {
        if (!sc.initialize(nullptr, 1920, 1080)) {
            return false;
        }
    }

    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();

    show_overlay_ = env_flag("MENDOZA_OVERLAY", true);
    verify_enabled_          = env_flag("MENDOZA_VERIFY_BACKBUFFER", true);
    precompile_gate_enabled_ = env_flag("MENDOZA_PRECOMPILE_GATE", true);
    if (const char* v = std::getenv("MENDOZA_PRECOMPILE_GATE_MAX_SEC"); v && *v) {
        const unsigned long parsed = std::strtoul(v, nullptr, 10);
        if (parsed >= 10u) precompile_gate_max_sec_ = static_cast<uint32_t>(parsed);
    }
    if (const char* v = std::getenv("MENDOZA_PRECOMPILE_CAPTURE_SEC"); v && *v) {
        const unsigned long parsed = std::strtoul(v, nullptr, 10);
        if (parsed >= 10u) precompile_capture_sec_ = static_cast<uint32_t>(parsed);
    }
    sync_interval_ = env_flag("MENDOZA_VSYNC", true) ? 1u : 0u;
    bink_mode_.store(static_cast<uint8_t>(bink_overlay_mode_from_env()), std::memory_order_relaxed);
    spdlog::info("[Dx12BinkOverlay] BinkOverlayMode inicial -> {} (env MENDOZA_BINK_OVERLAY_MODE, F2 rota)",
                 bink_overlay_mode_name(bink_mode()));

    // Create shared shader-visible CBV_SRV_UAV heap (slots 0..2 Bink2, slots 3..63 ImGui)
    D3D12_DESCRIPTOR_HEAP_DESC hd{};
    hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    hd.NumDescriptors = kSrvHeapSize;
    hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    HRESULT hr = ctx.device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&srv_heap_));
    if (FAILED(hr) || !srv_heap_) {
        spdlog::error("[Dx12BinkOverlay] CreateDescriptorHeap(SRV) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        return false;
    }
    srv_heap_->SetName(L"Mendoza_PresentSrvHeap");
    srv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    srv_used_.fill(false);
    for (uint32_t i = 0; i < kImGuiSrvBase; ++i) srv_used_[i] = true; // 0..2 Bink, 3..5 Guest PresentX

    if (!create_bink_pipeline()) {
        spdlog::warn("[Dx12BinkOverlay] Bink2 DX12 pipeline unavailable; continuing with ImGui only");
    }

    // Initialize ImGui (SDL3 + DX12) on the presentation thread
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    ImGui::StyleColorsDark();

    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.WindowBorderSize = 1.0f;
    style.Colors[ImGuiCol_WindowBg] = ImVec4(0.06f, 0.08f, 0.11f, 0.82f);

    bool sdl_imgui_init = false;
    if (sc.sdl_window()) {
        sdl_imgui_init = ImGui_ImplSDL3_InitForD3D(sc.sdl_window());
    }

    ImGui_ImplDX12_InitInfo init_info{};
    init_info.Device = ctx.device;
    init_info.CommandQueue = ctx.direct_queue;
    init_info.NumFramesInFlight = static_cast<int>(Dx12Swapchain::kBackBufferCount);
    init_info.RTVFormat = sc.format();
    init_info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    init_info.UserData = this;
    init_info.SrvDescriptorHeap = srv_heap_;
    init_info.SrvDescriptorAllocFn = &imgui_alloc_srv_cb;
    init_info.SrvDescriptorFreeFn = &imgui_free_srv_cb;

    // R3 Bloque 3.1: load Segoe UI Bold (19 px) & Regular (15.5 px) BEFORE ImGui_ImplDX12_Init().
    Dx12PrecompileUI::instance().load_fonts();

    if (ImGui_ImplDX12_Init(&init_info)) {
        imgui_ready_ = true;
        spdlog::info("[Dx12BinkOverlay] ImGui_ImplSDL3 + ImGui_ImplDX12 initialized (unified PresentX pass)");
    } else {
        spdlog::error("[Dx12BinkOverlay] ImGui_ImplDX12_Init failed; cleaning up partial ImGui state");
        if (sdl_imgui_init) {
            ImGui_ImplSDL3_Shutdown();
        }
        ImGui::DestroyContext();
    }

    ensure_graceful_shutdown_event();
    initialized_ = true;
    return true;
}

void Dx12BinkOverlay::release_bink_textures() {
    Dx12Swapchain::instance().wait_all_frames();
    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        if (upload_ring_[i] && upload_mapped_[i]) {
            upload_ring_[i]->Unmap(0, nullptr);
            upload_mapped_[i] = nullptr;
        }
        safe_release(upload_ring_[i]);
    }
    safe_release(tex_y_);
    safe_release(tex_cr_);
    safe_release(tex_cb_);
    bink_y_w_ = bink_y_h_ = bink_c_w_ = bink_c_h_ = 0;
    upload_slot_bytes_ = 0;
    last_uploaded_seq_ = 0;
    bink_textures_ready_ = false;
}

bool Dx12BinkOverlay::ensure_bink_textures(uint32_t y_w, uint32_t y_h, uint32_t c_w, uint32_t c_h) {
    if (bink_textures_ready_ && bink_y_w_ == y_w && bink_y_h_ == y_h &&
        bink_c_w_ == c_w && bink_c_h_ == c_h) {
        return true;
    }

    release_bink_textures();

    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();

    auto create_plane_tex = [&](uint32_t w, uint32_t h, const wchar_t* name,
                                uint32_t srv_slot, ID3D12Resource** out_tex) -> bool {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rd.Width = w;
        rd.Height = h;
        rd.DepthOrArraySize = 1;
        rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_R8_UNORM;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

        HRESULT hr = ctx.device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
            nullptr, IID_PPV_ARGS(out_tex));
        if (FAILED(hr) || !*out_tex) {
            spdlog::error("[Dx12BinkOverlay] CreateCommittedResource(Bink {}x{}) failed: 0x{:08X}",
                          w, h, static_cast<uint32_t>(hr));
            return false;
        }
        (*out_tex)->SetName(name);

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R8_UNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;

        D3D12_CPU_DESCRIPTOR_HANDLE dst = srv_heap_->GetCPUDescriptorHandleForHeapStart();
        dst.ptr += static_cast<SIZE_T>(srv_slot) * srv_stride_;
        ctx.device->CreateShaderResourceView(*out_tex, &srv, dst);
        return true;
    };

    if (!create_plane_tex(y_w, y_h, L"Mendoza_BinkTexY",  0, &tex_y_) ||
        !create_plane_tex(c_w, c_h, L"Mendoza_BinkTexCr", 1, &tex_cr_) ||
        !create_plane_tex(c_w, c_h, L"Mendoza_BinkTexCb", 2, &tex_cb_)) {
        release_bink_textures();
        return false;
    }

    bink_y_row_pitch_ = align_up_u32(y_w, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    bink_c_row_pitch_ = align_up_u32(c_w, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    const uint64_t y_bytes = static_cast<uint64_t>(bink_y_row_pitch_) * y_h;
    const uint64_t c_bytes = static_cast<uint64_t>(bink_c_row_pitch_) * c_h;
    bink_cr_off_ = align_up_u64(y_bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    bink_cb_off_ = align_up_u64(bink_cr_off_ + c_bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT);
    upload_slot_bytes_ = align_up_u64(bink_cb_off_ + c_bytes, 65536ULL);

    D3D12_HEAP_PROPERTIES up_hp{};
    up_hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC up_rd{};
    up_rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    up_rd.Width = upload_slot_bytes_;
    up_rd.Height = 1;
    up_rd.DepthOrArraySize = 1;
    up_rd.MipLevels = 1;
    up_rd.Format = DXGI_FORMAT_UNKNOWN;
    up_rd.SampleDesc.Count = 1;
    up_rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        HRESULT hr = ctx.device->CreateCommittedResource(
            &up_hp, D3D12_HEAP_FLAG_NONE, &up_rd,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr, IID_PPV_ARGS(&upload_ring_[i]));
        if (FAILED(hr) || !upload_ring_[i]) {
            spdlog::error("[Dx12BinkOverlay] CreateCommittedResource(UploadRing[{}]) failed: 0x{:08X}",
                          i, static_cast<uint32_t>(hr));
            release_bink_textures();
            return false;
        }
        wchar_t nm[64];
        swprintf_s(nm, L"Mendoza_BinkUploadRing_%u", i);
        upload_ring_[i]->SetName(nm);

        D3D12_RANGE no_read{0, 0};
        void* p = nullptr;
        if (FAILED(upload_ring_[i]->Map(0, &no_read, &p)) || !p) {
            release_bink_textures();
            return false;
        }
        upload_mapped_[i] = static_cast<uint8_t*>(p);
    }

    bink_y_w_ = y_w;
    bink_y_h_ = y_h;
    bink_c_w_ = c_w;
    bink_c_h_ = c_h;
    last_uploaded_seq_ = 0;
    bink_textures_ready_ = true;

    spdlog::info("[Dx12BinkOverlay] Allocated Bink2 DEFAULT textures Y={}x{} CrCb={}x{} + UploadRing ({} x {:.1f} MB)",
                 y_w, y_h, c_w, c_h, kSlotsInFlight,
                 static_cast<double>(upload_slot_bytes_) / (1024.0 * 1024.0));
    return true;
}

bool Dx12BinkOverlay::upload_bink_planes(ID3D12GraphicsCommandList* cmd,
                                         uint32_t frame_idx,
                                         const void* y_ptr, uint32_t y_pitch,
                                         const void* cr_ptr, uint32_t c_pitch,
                                         const void* cb_ptr) {
    if (!bink_textures_ready_ || frame_idx >= kSlotsInFlight || !upload_mapped_[frame_idx]) {
        return false;
    }

    uint8_t* base = upload_mapped_[frame_idx];
    const bool ok_y  = seh_copy_plane_rows(base, bink_y_row_pitch_, y_ptr, y_pitch, bink_y_w_, bink_y_h_);
    const bool ok_cr = seh_copy_plane_rows(base + bink_cr_off_, bink_c_row_pitch_, cr_ptr, c_pitch, bink_c_w_, bink_c_h_);
    const bool ok_cb = seh_copy_plane_rows(base + bink_cb_off_, bink_c_row_pitch_, cb_ptr, c_pitch, bink_c_w_, bink_c_h_);
    if (!ok_y || !ok_cr || !ok_cb) {
        return false;
    }

    D3D12_RESOURCE_BARRIER to_copy[3]{};
    ID3D12Resource* texs[3] = { tex_y_, tex_cr_, tex_cb_ };
    for (int i = 0; i < 3; ++i) {
        to_copy[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_copy[i].Transition.pResource = texs[i];
        to_copy[i].Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        to_copy[i].Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
        to_copy[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    }
    cmd->ResourceBarrier(3, to_copy);

    auto copy_one = [&](ID3D12Resource* dst_tex, uint64_t src_off,
                        uint32_t w, uint32_t h, uint32_t row_pitch) {
        D3D12_TEXTURE_COPY_LOCATION dst{};
        dst.pResource = dst_tex;
        dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dst.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION src{};
        src.pResource = upload_ring_[frame_idx];
        src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        src.PlacedFootprint.Offset = src_off;
        src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8_UNORM;
        src.PlacedFootprint.Footprint.Width = w;
        src.PlacedFootprint.Footprint.Height = h;
        src.PlacedFootprint.Footprint.Depth = 1;
        src.PlacedFootprint.Footprint.RowPitch = row_pitch;

        cmd->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    };

    copy_one(tex_y_,  0,           bink_y_w_, bink_y_h_, bink_y_row_pitch_);
    copy_one(tex_cr_, bink_cr_off_, bink_c_w_, bink_c_h_, bink_c_row_pitch_);
    copy_one(tex_cb_, bink_cb_off_, bink_c_w_, bink_c_h_, bink_c_row_pitch_);

    D3D12_RESOURCE_BARRIER to_srv[3]{};
    for (int i = 0; i < 3; ++i) {
        to_srv[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_srv[i].Transition.pResource = texs[i];
        to_srv[i].Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
        to_srv[i].Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        to_srv[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    }
    cmd->ResourceBarrier(3, to_srv);
    return true;
}

void Dx12BinkOverlay::pump_sdl_events(uint64_t present_frame) {
    auto& sc = Dx12Swapchain::instance();
    if (!sc.sdl_window()) return;

    SDL_Event ev;
    while (SDL_PollEvent(&ev)) {
        if (imgui_ready_) {
            ImGui_ImplSDL3_ProcessEvent(&ev);
        }
        const bool want_mouse = imgui_ready_ && ImGui::GetIO().WantCaptureMouse;
        mendoza::input::InputBridge::instance().on_sdl_event(ev, !want_mouse);

        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            sc.request_quit();
        } else if (ev.type == SDL_EVENT_WINDOW_RESIZED ||
                   ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(sc.sdl_window(), &w, &h);
            if (w > 0 && h > 0) {
                sc.resize(static_cast<uint32_t>(w), static_cast<uint32_t>(h));
            }
        } else if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat) {
            if (ev.key.scancode == SDL_SCANCODE_F1) {
                show_overlay_ = !show_overlay_;
            } else if (ev.key.scancode == SDL_SCANCODE_F2) {
                cycle_bink_mode();
            } else if (ev.key.scancode == SDL_SCANCODE_F3) {
                Dx12StageInspector::instance().cycle_view_mode();
            } else if (ev.key.scancode == SDL_SCANCODE_F4) {
                Dx12StageInspector::instance().request_manual_probe();
            } else if (ev.key.scancode == SDL_SCANCODE_F12) {
                spdlog::info("[Dx12BinkOverlay] F12 pressed (RenderDoc api_loaded={})",
                             mendoza::diagnostics::rdoc::api_loaded());
            }
        }
    }

    const bool allow_keys  = !(imgui_ready_ && ImGui::GetIO().WantCaptureKeyboard);
    const bool allow_mouse = !(imgui_ready_ && ImGui::GetIO().WantCaptureMouse);
    mendoza::input::InputBridge::instance().poll(allow_keys, allow_mouse, present_frame);
}

bool Dx12BinkOverlay::should_capture_verify(uint64_t frame,
                                            bool bink_active,
                                            bool bink_just_changed,
                                            uint32_t dx12_draws) const {
    if (!verify_enabled_) return false;
    if (bink_just_changed) return true;
    if (!bink_active && dx12_draws >= 500u) {
        if (world3d_frames_seen_ == 1u || world3d_frames_seen_ == 5u ||
            world3d_frames_seen_ == 15u || world3d_frames_seen_ == 30u ||
            (world3d_frames_seen_ % 60u) == 0u) {
            return true;
        }
    }
    switch (frame) {
        case 1:
        case 30:
        case 120:
        case 300:
        case 600:
        case 900:
        case 1080:
        case 1200:
        case 1350:
        case 1500:
            return true;
        default:
            break;
    }
    if (bink_active && (frame % 180u) == 0) return true;
    if ((frame % verify_every_n_) == 0) return true;
    return false;
}

bool Dx12BinkOverlay::render_and_present(uint64_t present_frame,
                                         double fps,
                                         uint32_t draws,
                                         uint32_t dx12_draws,
                                         uint32_t dxil_ok,
                                         uint32_t dx12_pso,
                                         uint64_t guest_present_va,
                                         uint64_t invalid_guest_descs,
                                         bool& out_bink_active,
                                         bool& out_guest_blitted,
                                         uint32_t& out_bink_w,
                                         uint32_t& out_bink_h) {
    auto& sc = Dx12Swapchain::instance();
    // R3c.1 Bloque 1: Always pump Win32 + SDL3 messages before any early return so clicks/close never freeze.
    Dx12Swapchain::pump_hwnd_messages_if_owner(sc.hwnd());

    if (!initialized_ && !initialize()) {
        pump_sdl_events(present_frame);
        out_bink_active = false;
        out_guest_blitted = false;
        out_bink_w = 0;
        out_bink_h = 0;
        return false;
    }

    pump_sdl_events(present_frame);
    if (check_graceful_shutdown_requested()) {
        perform_graceful_shutdown_and_exit();
    }

    if (Dx12ContextManager::instance().device_lost_count() > 0u || !sc.is_valid()) {
        if (Dx12ContextManager::instance().device_lost_count() > 0u &&
            !device_lost_title_updated_ && sc.hwnd()) {
            const auto& ctx = Dx12ContextManager::instance().ctx();
            const HRESULT reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : E_FAIL;
            wchar_t cur_title[256]{};
            GetWindowTextW(sc.hwnd(), cur_title, static_cast<int>(sizeof(cur_title) / sizeof(cur_title[0])));
            wchar_t new_title[320]{};
            swprintf_s(new_title, L"%s [GPU DEVICE_REMOVED 0x%08X]",
                       cur_title[0] ? cur_title : L"Mendoza | GTA VI",
                       static_cast<uint32_t>(reason));
            SetWindowTextW(sc.hwnd(), new_title);
            device_lost_title_updated_ = true;
        }
        maybe_write_watchdog_heartbeat(false, present_frame, dx12_draws, world3d_frames_seen_ > 0u);
        Sleep(16);
        out_bink_active = false;
        out_guest_blitted = false;
        out_bink_w = 0;
        out_bink_h = 0;
        return false;
    }

    const double xinput_ms =
        static_cast<double>(mendoza::input::InputBridge::instance().last_poll_total_us()) * 1e-3;
    const auto exec_sub = Dx12CommandExecutor::instance().consume_frame_exec_batch_subtimes();
    const double exec_batch_ms = static_cast<double>(exec_sub.total_us) * 1e-3;
    const double exec_det_ms   = static_cast<double>(exec_sub.detile_us) * 1e-3;
    const double exec_wait_ms  = static_cast<double>(exec_sub.wait_us) * 1e-3;
    const double exec_dbuf_ms  = static_cast<double>(exec_sub.dirty_buf_us) * 1e-3;
    const double exec_ops_ms   = static_cast<double>(exec_sub.ops_us) * 1e-3;
    const double exec_uma_ms   = static_cast<double>(exec_sub.uma_us) * 1e-3;
    double bink_upload_ms = 0.0;

    uint32_t frame_idx = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    ID3D12Resource* bb = nullptr;
    ID3D12GraphicsCommandList* cmd = sc.begin_frame(frame_idx, rtv, bb);
    if (!cmd) return false;

    const float bg_col[4] = {0.043f, 0.055f, 0.078f, 1.0f};
    cmd->ClearRenderTargetView(rtv, bg_col, 0, nullptr);

    // v0.11 Ronda 1: discriminador FMV fullscreen vs TV in-world (pre-skip).
    // in_active_3d_world usa draws ya consumidos este frame (antes de skip).
    const bool in_3d_world_now = (dx12_draws >= 500u);
    mendoza::bink::BinkCandidates bcand{};
    const bool has_cand = mendoza::bink::get_bink_candidates(in_3d_world_now, bcand);
    bink_suppressed_count_ = bcand.suppressed_inworld_count;
    bink_suppressed_w_     = bcand.suppressed_w;
    bink_suppressed_h_     = bcand.suppressed_h;
    mendoza::bink::BinkFramePlaneInfo bink{};
    bool show_bink = false;
    {
        const BinkOverlayMode mode = bink_mode();
        if (mode != BinkOverlayMode::ForceOff && has_cand) {
            if (mode == BinkOverlayMode::ForceOn) {
                // ForceOn: dibuja el activo principal (mayor area) aunque sea TV.
                show_bink = bcand.has_any;
                if (show_bink) bink = bcand.any;
            } else {
                // Auto: solo FMV calificado sustituye el swapchain.
                show_bink = bcand.has_fmv;
                if (show_bink) bink = bcand.fmv;
            }
        }
    }
    const bool has_bink = show_bink &&
                          bink.active && !bink.paused &&
                          bink.y_ptr && bink.cr_ptr && bink.cb_ptr &&
                          bink.y_w > 0 && bink.y_h > 0 && bink.c_w > 0 && bink.c_h > 0;

    bool bink_drawn = false;
    if (has_bink && bink_pso_ && bink_rs_) {
        const auto up_t0 = std::chrono::steady_clock::now();
        const bool tex_ok = ensure_bink_textures(bink.y_w, bink.y_h, bink.c_w, bink.c_h);
        if (tex_ok) {
            if (bink.decode_seq != last_uploaded_seq_ || last_uploaded_seq_ == 0) {
                const uint32_t yp = bink.y_pitch >= bink.y_w ? bink.y_pitch : bink.y_w;
                const uint32_t cp = bink.c_pitch >= bink.c_w ? bink.c_pitch : bink.c_w;
                if (upload_bink_planes(cmd, frame_idx,
                                       reinterpret_cast<const void*>(bink.y_ptr), yp,
                                       reinterpret_cast<const void*>(bink.cr_ptr), cp,
                                       reinterpret_cast<const void*>(bink.cb_ptr))) {
                    last_uploaded_seq_ = bink.decode_seq;
                }
            }
        }
        const auto up_t1 = std::chrono::steady_clock::now();
        bink_upload_ms = std::chrono::duration<double, std::milli>(up_t1 - up_t0).count();

        if (tex_ok) {

            // Preserve video aspect ratio (letterbox/pillarbox)
            const float win_aspect = static_cast<float>(sc.width()) / static_cast<float>((std::max<uint32_t>)(sc.height(), 1u));
            const float vid_aspect = static_cast<float>(bink.y_w) / static_cast<float>((std::max<uint32_t>)(bink.y_h, 1u));
            float uv_const[4] = {1.0f, 1.0f, 0.0f, 0.0f};
            if (win_aspect > vid_aspect) {
                const float sx = win_aspect / vid_aspect;
                uv_const[0] = sx;
                uv_const[2] = 0.5f * (1.0f - sx);
            } else if (win_aspect < vid_aspect) {
                const float sy = vid_aspect / win_aspect;
                uv_const[1] = sy;
                uv_const[3] = 0.5f * (1.0f - sy);
            }

            ID3D12DescriptorHeap* heaps[1] = { srv_heap_ };
            cmd->SetDescriptorHeaps(1, heaps);
            cmd->SetGraphicsRootSignature(bink_rs_);
            cmd->SetPipelineState(bink_pso_);
            cmd->SetGraphicsRoot32BitConstants(0, 4, uv_const, 0);
            cmd->SetGraphicsRootDescriptorTable(1, srv_heap_->GetGPUDescriptorHandleForHeapStart());
            cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cmd->DrawInstanced(3, 1, 0, 0);
            bink_drawn = true;
        }
    }

    const bool bink_just_ended = (last_bink_active_ && !bink_drawn);
    if (bink_just_ended && last_bink_w_ >= 3840u) {
        // Hold pure black for 3 frames after 4K Rockstar Bink2 teardown so the guest's
        // zeroed YCbCr quad (green 0,207,0) never flashes on screen.
        post_bink4k_black_hold_frames_ = 3u;
    }
    if (bink_drawn) {
        last_bink_w_ = bink.y_w;
        post_bink4k_black_hold_frames_ = 0u;
    }

    bool guest_blitted = false;
    bool stage_vis_drawn = false;
    if (!bink_drawn) {
        auto& si = Dx12StageInspector::instance();
        if (world3d_frames_seen_ > 0u || dx12_draws >= 500u) {
            loading_backdrop_retired_ = true;
            si.apply_force_3d_vis_if_needed(true);
        }
        if (post_bink4k_black_hold_frames_ > 0u) {
            --post_bink4k_black_hold_frames_;
            const float pure_black[4] = {0.0f, 0.0f, 0.0f, 1.0f};
            cmd->ClearRenderTargetView(rtv, pure_black, 0, nullptr);
        } else {
            // BUG 1 fix: Always blit the full game frame first (never replace it with an empty
            // QUAD 2x2 under the [EN VIVO] toast). Overlay StageInspector only when no live toast
            // is active and at least one stage target has captured content.
            if (guest_present_va != 0) {
                guest_blitted = try_blit_guest_present(cmd, frame_idx, guest_present_va, sc.width(), sc.height(), dx12_draws);
                // R3c.1 Bloque 2: NEVER overwrite loading backdrop reference with black fade (dx12_draws <= 2)
                // or a 3D frame (dx12_draws >= 500).
                if (guest_blitted && world3d_frames_seen_ == 0u && dx12_draws > 2u && dx12_draws < 500u) {
                    last_valid_loading_guest_va_ = guest_present_va;
                }
            }
            const auto snap_now = Dx12PipelineManager::instance().precompile_progress();
            const bool toast_now = Dx12PrecompileUI::instance().is_toast_active() ||
                                   (mode_a_completed_ && snap_now.pending_total > 0u);
            if (!toast_now && si.view_mode() != StageViewMode::Normal && si.has_any_stage_content()) {
                stage_vis_drawn = si.render_view(cmd, sc.width(), sc.height());
            }
        }
    }

    // R3c.1 Bloque 2: Snapshot the real pre-3D loading screen (Bink2 Art Deco 2560x1440 or guest UI/loading)
    // into a dedicated GPU texture BEFORE ImGui HUD is drawn, strictly forbidding dx12_draws <= 2 or >= 500.
    if (bb && world3d_frames_seen_ == 0u && dx12_draws < 500u &&
        (bink_drawn || (guest_blitted && dx12_draws > 2u))) {
        capture_loading_backdrop_snapshot(cmd, bb);
        loading_snapshot_draws_ = bink_drawn ? 100u : dx12_draws;
    }

    const bool bink_just_changed = (bink_drawn != last_bink_active_);
    last_bink_active_ = bink_drawn;
    // Candado v0.11: replacing solo si dibujo FMV real (Auto/ForceOn calificado).
    bink_replacing_.store(bink_drawn, std::memory_order_relaxed);

    out_bink_active = bink_drawn;
    out_guest_blitted = guest_blitted;
    out_bink_w = bink_drawn ? bink.y_w : 0;
    out_bink_h = bink_drawn ? bink.y_h : 0;

    // Render ImGui in the exact same PresentX command list & RTV pass
    PresentOverlayStats st{};
    st.frame_count = present_frame;
    st.fps = fps;
    st.draws = draws;
    st.dx12_draws = dx12_draws + (bink_drawn ? 1u : 0u);
    st.dxil_ok = dxil_ok;
    st.dx12_pso = dx12_pso;
    st.invalid_guest_descs = invalid_guest_descs;
    st.bink_decode_seq = bink.decode_seq;
    st.bink_w = out_bink_w;
    st.bink_h = out_bink_h;
    st.bink_mode = static_cast<uint8_t>(bink_mode());
    st.bink_suppressed_count = bink_suppressed_count_;
    st.bink_suppressed_w     = bink_suppressed_w_;
    st.bink_suppressed_h     = bink_suppressed_h_;
    st.bink_active = bink_drawn;
    st.guest_blitted = guest_blitted;
    st.in_3d_world = (!bink_drawn && (world3d_frames_seen_ > 0u || dx12_draws >= 500u));
    st.iat_hooks = iat_hooks_.load(std::memory_order_relaxed);
    st.vram_budget_mb = vram_budget_mb_.load(std::memory_order_relaxed);

    draw_imgui_hud(st);
    if (imgui_ready_) {
        if (ImDrawData* draw_data = ImGui::GetDrawData()) {
            ID3D12DescriptorHeap* heaps[1] = { srv_heap_ };
            cmd->SetDescriptorHeaps(1, heaps);
            ImGui_ImplDX12_RenderDrawData(draw_data, cmd);
        }
    }

    if (!bink_drawn && st.dx12_draws >= 500u) {
        ++world3d_frames_seen_;
    }
    std::string witness_png_path;
    const bool do_witness = consume_watchdog_capture_request(present_frame, witness_png_path);
    const bool do_verify = do_witness || should_capture_verify(present_frame, bink_drawn, bink_just_changed, st.dx12_draws);
    const char* tag = do_witness ? "watchdog_witness" : (bink_drawn ? "bink2_4k" : (stage_vis_drawn ? "stage_vis" : (guest_blitted ? "guest_blit" : "imgui_hud")));
    const auto pr_t0 = std::chrono::steady_clock::now();
    const bool presented = sc.end_frame_and_present(
        frame_idx, sync_interval_, do_verify, present_frame, tag,
        nullptr, do_witness ? witness_png_path.c_str() : nullptr);
    const auto pr_t1 = std::chrono::steady_clock::now();
    if (do_witness && presented) {
        spdlog::info("[Watchdog-Witness] png={}", witness_png_path);
    }
    maybe_write_watchdog_heartbeat(false, present_frame, st.dx12_draws, st.in_3d_world);
    const double present_ms = std::chrono::duration<double, std::milli>(pr_t1 - pr_t0).count();

    auto flush_bink_perf = [&](uint64_t fnum) {
        if (bink_perf_samples_ == 0u) return;
        const double inv = 1.0 / static_cast<double>(bink_perf_samples_);
        spdlog::info(
            "[Bink2-Perf] frame={} samples={} avg_ms(xinput={:.2f} bink_upload={:.2f} exec_batch={:.2f}[det={:.2f} wait={:.2f} dbuf={:.2f} ops={:.2f} uma_pre={:.2f}] present={:.2f}) fps={:.1f}",
            fnum, bink_perf_samples_,
            bink_perf_xinput_ms_ * inv,
            bink_perf_upload_ms_ * inv,
            bink_perf_exec_ms_ * inv,
            bink_perf_exec_det_ms_ * inv,
            bink_perf_exec_wait_ms_ * inv,
            bink_perf_exec_dbuf_ms_ * inv,
            bink_perf_exec_ops_ms_ * inv,
            bink_perf_exec_uma_ms_ * inv,
            bink_perf_present_ms_ * inv,
            fps);
        bink_perf_samples_      = 0;
        bink_perf_xinput_ms_    = 0.0;
        bink_perf_upload_ms_    = 0.0;
        bink_perf_exec_ms_      = 0.0;
        bink_perf_exec_det_ms_  = 0.0;
        bink_perf_exec_wait_ms_ = 0.0;
        bink_perf_exec_dbuf_ms_ = 0.0;
        bink_perf_exec_ops_ms_  = 0.0;
        bink_perf_exec_uma_ms_  = 0.0;
        bink_perf_present_ms_   = 0.0;
    };

    if (bink_drawn) {
        bink_perf_xinput_ms_    += xinput_ms;
        bink_perf_upload_ms_    += bink_upload_ms;
        bink_perf_exec_ms_      += exec_batch_ms;
        bink_perf_exec_det_ms_  += exec_det_ms;
        bink_perf_exec_wait_ms_ += exec_wait_ms;
        bink_perf_exec_dbuf_ms_ += exec_dbuf_ms;
        bink_perf_exec_ops_ms_  += exec_ops_ms;
        bink_perf_exec_uma_ms_  += exec_uma_ms;
        bink_perf_present_ms_   += present_ms;
        ++bink_perf_samples_;
        if (bink_perf_samples_ >= 60u) {
            flush_bink_perf(present_frame);
        }
    } else {
        if (bink_perf_samples_ > 0u) {
            flush_bink_perf(present_frame);
        }
        if (st.dx12_draws >= 500u) {
            world3d_perf_exec_ms_    += exec_batch_ms;
            world3d_perf_det_ms_     += exec_det_ms;
            world3d_perf_wait_ms_    += exec_wait_ms;
            world3d_perf_dbuf_ms_    += exec_dbuf_ms;
            world3d_perf_ops_ms_     += exec_ops_ms;
            world3d_perf_uma_ms_     += exec_uma_ms;
            world3d_perf_present_ms_ += present_ms;
            ++world3d_perf_samples_;
            if (world3d_perf_samples_ >= 15u || world3d_frames_seen_ == 1u) {
                const double inv = 1.0 / static_cast<double>(world3d_perf_samples_);
                const auto ms = Dx12MemoryManager::instance().get_stats();
                // Read-only telemetry appended to this log line only (no Bink2/PresentX/overlay logic touched).
                static Dx12UmaTelemetry s_world3d_uma_prev{};
                const std::string uma_win = Dx12ResourceTracker::instance().format_uma_telemetry_since(
                    s_world3d_uma_prev);
                const std::string skip_str = Dx12MemoryManager::format_promotion_telemetry(
                    Dx12MemoryManager::instance().get_promotion_telemetry());
                spdlog::info(
                    "[World3D-Perf] frame={} w3d_f={} draws={} samples={} avg_ms(exec_batch={:.2f}[det={:.2f} wait={:.2f} dbuf={:.2f} ops={:.2f} uma_pre={:.2f}] present={:.2f}) fps={:.1f} up(ov={} stalls={} wraps={}) {} {}",
                    present_frame, world3d_frames_seen_, st.dx12_draws, world3d_perf_samples_,
                    world3d_perf_exec_ms_ * inv,
                    world3d_perf_det_ms_ * inv,
                    world3d_perf_wait_ms_ * inv,
                    world3d_perf_dbuf_ms_ * inv,
                    world3d_perf_ops_ms_ * inv,
                    world3d_perf_uma_ms_ * inv,
                    world3d_perf_present_ms_ * inv,
                    fps,
                    ms.upload_overflow_count, ms.upload_fence_stalls, ms.upload_wrap_count,
                    uma_win, skip_str);
                world3d_perf_samples_    = 0;
                world3d_perf_exec_ms_    = 0.0;
                world3d_perf_det_ms_     = 0.0;
                world3d_perf_wait_ms_    = 0.0;
                world3d_perf_dbuf_ms_    = 0.0;
                world3d_perf_ops_ms_     = 0.0;
                world3d_perf_uma_ms_     = 0.0;
                world3d_perf_present_ms_ = 0.0;
            }
        } else if (exec_batch_ms >= 250.0 && world3d_slow_logs_ < 20u) {
            ++world3d_slow_logs_;
            const auto ms = Dx12MemoryManager::instance().get_stats();
            spdlog::info(
                "[World3D-SlowFrame] frame={} draws={} exec_batch={:.2f}[det={:.2f} wait={:.2f} dbuf={:.2f} ops={:.2f} uma_pre={:.2f}] present={:.2f} fps={:.1f} up(ov={} stalls={} wraps={})",
                present_frame, st.dx12_draws,
                exec_batch_ms, exec_det_ms, exec_wait_ms, exec_dbuf_ms, exec_ops_ms, exec_uma_ms,
                present_ms, fps,
                ms.upload_overflow_count, ms.upload_fence_stalls, ms.upload_wrap_count);
        }
    }

    if (Dx12FrameDump::instance().is_enabled()) {
        Dx12FrameDump::instance().finalize_present_bb(
            present_frame, tag, bb, D3D12_RESOURCE_STATE_PRESENT,
            st.dx12_draws, dxil_ok, dx12_pso, invalid_guest_descs);
    }
    return presented;
}

namespace {

// Safely toggles the engine's native Xbox suspend-pause flag for its 30s render-thread watchdog
// (game_scarlett_master.exe+0x2215B50 checks byte [base+0x71B6330], reset flag [base+0x71B6331]).
// Without this, holding PresentX >30s in Mode A triggers an intentional null-write crash (0x4D8BD421).
bool probe_watchdog_signature(uintptr_t base) noexcept {
    static constexpr uint8_t kSig[9] = {0x8A, 0x0D, 0xDA, 0x07, 0xFA, 0x04, 0xF6, 0xC1, 0x01};
    __try {
        const auto* p = reinterpret_cast<const uint8_t*>(base + 0x2215B50ULL);
        return std::memcmp(p, kSig, sizeof(kSig)) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::mutex& watchdog_mtx() noexcept {
    static std::mutex m;
    return m;
}
int g_watchdog_hold_refs = 0;
uint8_t g_watchdog_prev_val = 0u;
volatile uint8_t* g_watchdog_pause_flag = nullptr;
volatile uint8_t* g_watchdog_reset_flag = nullptr;

bool ensure_watchdog_flags_locked() noexcept {
    if (g_watchdog_pause_flag && g_watchdog_reset_flag) return true;
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe) return false;
    const auto base = reinterpret_cast<uintptr_t>(exe);
    if (!probe_watchdog_signature(base)) return false;
    g_watchdog_pause_flag = reinterpret_cast<volatile uint8_t*>(base + 0x71B6330ULL);
    g_watchdog_reset_flag = reinterpret_cast<volatile uint8_t*>(base + 0x71B6331ULL);
    return true;
}

} // namespace

ScopedGameWatchdogHold::ScopedGameWatchdogHold(bool enable, bool quiet) noexcept
    : quiet_(quiet) {
    if (!enable) return;
    std::lock_guard lk(watchdog_mtx());
    if (!ensure_watchdog_flags_locked()) return;
    if (g_watchdog_hold_refs == 0) {
        g_watchdog_prev_val = *g_watchdog_pause_flag;
        *g_watchdog_pause_flag = 1u;
        if (!quiet_) {
            spdlog::info("[PrecompileGate] Game 30s watchdog paused safely (flag=0x{:016X} prev={})",
                         static_cast<uint64_t>(reinterpret_cast<uintptr_t>(g_watchdog_pause_flag)),
                         static_cast<unsigned>(g_watchdog_prev_val));
        }
    }
    ++g_watchdog_hold_refs;
    active_ = true;
}

ScopedGameWatchdogHold::~ScopedGameWatchdogHold() noexcept {
    if (!active_) return;
    std::lock_guard lk(watchdog_mtx());
    if (g_watchdog_hold_refs > 0) {
        --g_watchdog_hold_refs;
        if (g_watchdog_hold_refs == 0 && g_watchdog_pause_flag && g_watchdog_reset_flag) {
            *g_watchdog_reset_flag = 1u;
            *g_watchdog_pause_flag = g_watchdog_prev_val;
            if (!quiet_) {
                spdlog::info("[PrecompileGate] Game 30s watchdog resumed (timer reset, restored={})",
                             static_cast<unsigned>(g_watchdog_prev_val));
            }
        }
    }
}

namespace {

class ScopedGameWatchdogPause {
public:
    ScopedGameWatchdogPause() noexcept : hold_(true, false) {}
private:
    ScopedGameWatchdogHold hold_;
};

} // namespace

void pulse_game_watchdog_reset() noexcept {
    static std::atomic<int> s_init_state{0}; // 0=uninit, 1=ready, -1=unavailable
    static volatile uint8_t* s_reset_flag = nullptr;
    int st = s_init_state.load(std::memory_order_acquire);
    if (st == 0) {
        HMODULE exe = GetModuleHandleW(nullptr);
        if (exe) {
            const auto base = reinterpret_cast<uintptr_t>(exe);
            if (probe_watchdog_signature(base)) {
                s_reset_flag = reinterpret_cast<volatile uint8_t*>(base + 0x71B6331ULL);
                s_init_state.store(1, std::memory_order_release);
                spdlog::info("[Dx12Debug] Game 30s watchdog keep-alive armed (reset_flag=0x{:016X})",
                             static_cast<uint64_t>(base + 0x71B6331ULL));
                st = 1;
            } else {
                s_init_state.store(-1, std::memory_order_release);
                st = -1;
            }
        } else {
            s_init_state.store(-1, std::memory_order_release);
            st = -1;
        }
    }
    if (st == 1 && s_reset_flag) {
        *s_reset_flag = 1u;
    }
}

void Dx12BinkOverlay::run_precompile_gate_if_needed(uint64_t present_frame,
                                                    double fps,
                                                    uint32_t draws,
                                                    uint32_t dx12_draws,
                                                    uint64_t guest_present_va,
                                                    uint64_t invalid_guest_descs) {
    if (!initialized_ || !precompile_gate_enabled_) return;
    // Strict Gate 1 lock: NEVER trigger during Bink2 4K intro (3840x2160) or Onboarding.
    if (mendoza::bink::is_bink_video_active()) return;
    const bool post_onboarding = mendoza::os::has_post_onboarding_gamesave();
    // R3c.1: Wait until the actual post-Terms loading screen (#20202C, dx12_draws in 4..20)
    // is active for at least 3 consecutive frames before latching ModeA, so we NEVER pop up
    // over the Terms of Service screen (dx12_draws ~42) and instead loop the real loading screen.
    if (post_onboarding && world3d_frames_seen_ == 0u && dx12_draws >= 4u && dx12_draws <= 20u) {
        ++loading_screen_frames_seen_;
    } else if (!post_onboarding) {
        loading_screen_frames_seen_ = 0u;
    }
    const bool in_loading_screen = post_onboarding && (loading_screen_frames_seen_ >= 3u);
    const bool in_loading_or_3d = in_loading_screen || (dx12_draws >= 500u) || (world3d_frames_seen_ > 0u);
    if (!in_loading_or_3d) return;

    // R3b Bloque 4: Never mute audio outside Mode A. Guarantee unmuted state outside the gate.
    auto& pipe = Dx12PipelineManager::instance();
    auto snap = pipe.precompile_progress();

    // R3c Bloque 2: Strict ONE-SHOT Mode A per session. Once Mode A has run (drained or timed out),
    // NEVER re-block PresentX or re-mute audio; any late PSOs compile asynchronously in Mode B.
    if (mode_a_completed_) {
        return;
    }

    // R3c.1 Bloque 2: Trigger proactive manifest prewarm IMMEDIATELY upon entering post-onboarding loading
    // BEFORE checking pending_total < kModeABurstThreshold, so ModeA runs right after confirming Terms
    // instead of waiting 30s for the first black 3D frame.
    if (post_onboarding && !post_onboarding_prewarm_done_) {
        post_onboarding_prewarm_done_ = true;
        pipe.trigger_proactive_prewarm_from_manifest();
        snap = pipe.precompile_progress();
    }

    constexpr uint64_t kModeABurstThreshold = 10u;
    if (snap.pending_total < kModeABurstThreshold) {
        return;
    }

    auto& sc = Dx12Swapchain::instance();
    if (!sc.is_valid()) return;

    if (ID3D12Device* dev = Dx12ContextManager::instance().ctx().device) {
        const HRESULT dr = dev->GetDeviceRemovedReason();
        if (FAILED(dr)) {
            spdlog::error("[PrecompileGate] ModeA aborted before ENTER: device already removed (hr=0x{:08X})",
                          static_cast<uint32_t>(dr));
            Dx12ContextManager::instance().dump_dred_report(dr);
            return;
        }
    }

    // R3b Bloque 1/2: Pull in any newly registered manifest PSOs before entering Mode A.
    pipe.trigger_proactive_prewarm_from_manifest();
    snap = pipe.precompile_progress();

    ScopedGameWatchdogPause wdog_pause;
    struct ScopedLoadingAudioMute {
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ScopedLoadingAudioMute() {
            mendoza::audio::set_loading_audio_mute(true);
        }
        ~ScopedLoadingAudioMute() {
            mendoza::audio::set_loading_audio_mute(false);
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            spdlog::info("[PrecompileGate] ModeA audio unmuted immediately (muted_for={:.1f}s)", s);
        }
    } audio_mute_guard;
    struct ScopedLoadingGateTurbo {
        Dx12PipelineManager& pm;
        bool armed = false;
        explicit ScopedLoadingGateTurbo(Dx12PipelineManager& p) : pm(p) {}
        void arm() {
            if (!armed) {
                armed = true;
                pm.set_loading_gate_turbo(true);
            }
        }
        ~ScopedLoadingGateTurbo() {
            if (armed) {
                pm.set_loading_gate_turbo(false);
            }
        }
    } turbo_guard(pipe);

    const auto gate_t0 = std::chrono::steady_clock::now();
    auto last_log_tp   = gate_t0;
    auto last_cap_tp   = gate_t0 - std::chrono::seconds(precompile_capture_sec_);
    bool took_initial_cap = false;

    const uint64_t base_done = snap.completed_jobs;
    const uint64_t base_fb   = snap.fallback_uses;
    uint64_t peak_total      = snap.pending_total;

    std::string cap_dir;
    if (const char* env_cd = std::getenv("MENDOZA_PRECOMPILE_CAPTURE_DIR"); env_cd && *env_cd) {
        cap_dir = env_cd;
        std::error_code ec;
        std::filesystem::create_directories(cap_dir, ec);
    }

    spdlog::info(
        "[PrecompileGate] ModeA ENTER frame={} post_onb={} w3d_f={} dx12_draws={} pending={} (dxil={} var={}) max_sec={} cap_dir={}",
        present_frame, post_onboarding ? 1 : 0, world3d_frames_seen_, dx12_draws,
        snap.pending_total, snap.pending_dxil_jobs, snap.pending_variant_jobs,
        precompile_gate_max_sec_, cap_dir.empty() ? "<none>" : cap_dir);

    uint32_t tick_idx = 0;
    bool timed_out = false;
    double zero_since_s = -1.0;
    constexpr double kZeroStabilizationSec = 0.8;
    while (true) {
        const auto tick_t0 = std::chrono::steady_clock::now();
        const double elapsed_s = std::chrono::duration<double>(tick_t0 - gate_t0).count();

        // Pump native Win32 messages explicitly + SDL3 events to guarantee 0 Window Ghosting
        // and keep Steam Link / ImGui / resize / close responsive.
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        pump_sdl_events(present_frame);
        maybe_write_watchdog_heartbeat(true, present_frame, dx12_draws, world3d_frames_seen_ > 0u);
        if (check_graceful_shutdown_requested()) {
            spdlog::warn("[PrecompileGate] ModeA interrupted by graceful shutdown after {:.1f}s", elapsed_s);
            perform_graceful_shutdown_and_exit();
        }
        if (Dx12ContextManager::instance().device_lost_count() > 0u) {
            spdlog::warn("[PrecompileGate] ModeA interrupted (quit=0 device_lost={}) after {:.1f}s",
                         Dx12ContextManager::instance().device_lost_count(), elapsed_s);
            break;
        }

        snap = pipe.precompile_progress();
        const uint64_t delta_done = (snap.completed_jobs >= base_done)
            ? (snap.completed_jobs - base_done) : 0u;
        const uint64_t needed = delta_done + snap.pending_total;
        if (needed > peak_total) peak_total = needed;

        if (elapsed_s >= static_cast<double>(precompile_gate_max_sec_)) {
            timed_out = true;
        }

        if (snap.pending_total == 0u) {
            if (zero_since_s < 0.0) {
                zero_since_s = elapsed_s;
            }
        } else {
            zero_since_s = -1.0;
        }
        const bool zero_stable_ok = (zero_since_s >= 0.0) &&
                                    ((elapsed_s - zero_since_s) >= kZeroStabilizationSec);
        const bool exiting_now = (zero_stable_ok && tick_idx >= 1u) || timed_out;

        // Decide periodic screenshot capture (initial right after first presented frame, every precompile_capture_sec_, and final).
        bool do_cap = false;
        bool is_watchdog_witness = false;
        std::string cap_path;
        if (consume_watchdog_capture_request(present_frame, cap_path)) {
            do_cap = true;
            is_watchdog_witness = true;
        } else if (!cap_dir.empty()) {
            const double since_cap = std::chrono::duration<double>(tick_t0 - last_cap_tp).count();
            if ((!took_initial_cap && tick_idx >= 1u) ||
                (took_initial_cap && since_cap >= static_cast<double>(precompile_capture_sec_)) ||
                exiting_now) {
                do_cap = true;
                char fname[96]{};
                std::snprintf(fname, sizeof(fname), "cold_progress_%03u_f%llu_%us.png",
                              precompile_capture_seq_ + 1u,
                              static_cast<unsigned long long>(present_frame),
                              static_cast<unsigned>(elapsed_s));
                cap_path = (std::filesystem::path(cap_dir) / fname).string();
            }
        }

        const auto t_sub0 = std::chrono::steady_clock::now();
        uint32_t frame_idx = 0;
        D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
        ID3D12Resource* bb = nullptr;
        ID3D12GraphicsCommandList* cmd = sc.begin_frame(frame_idx, rtv, bb);
        const auto t_sub1 = std::chrono::steady_clock::now();
        auto t_sub2 = t_sub1;
        auto t_sub3 = t_sub1;
        auto t_sub4 = t_sub1;
        bool frame_presented = false;
        if (cmd) {
            const float bg_col[4] = {0.043f, 0.024f, 0.094f, 1.0f};
            cmd->ClearRenderTargetView(rtv, bg_col, 0, nullptr);
            // R3c Bloque 3: Use dedicated GPU snapshot of the real pre-3D loading screen.
            // NEVER sample a 3D frame (dx12_draws >= 500) as loading backdrop; if no valid
            // pre-3D snapshot exists, fall back cleanly to the Vice City synthetic backdrop.
            bool guest_blitted = false;
            if (loading_snapshot_valid_) {
                guest_blitted = try_blit_loading_snapshot(cmd, sc.width(), sc.height());
            } else if (last_valid_loading_guest_va_ != 0u && dx12_draws < 500u) {
                guest_blitted = try_blit_guest_present(cmd, frame_idx, last_valid_loading_guest_va_,
                                                       sc.width(), sc.height(), dx12_draws);
            }

            const auto pstats = pipe.stats();
            PresentOverlayStats st{};
            st.frame_count         = present_frame;
            st.fps                 = fps;
            st.draws               = draws;
            st.dx12_draws          = dx12_draws;
            st.dxil_ok             = static_cast<uint32_t>(pstats.dxil_ok);
            st.dx12_pso            = static_cast<uint32_t>(pstats.pso_gfx_ready + pstats.pso_cs_ready);
            st.invalid_guest_descs = invalid_guest_descs;
            st.bink_mode           = static_cast<uint8_t>(bink_mode());
            st.bink_active         = false;
            st.guest_blitted       = guest_blitted;
            st.in_3d_world         = true;
            st.iat_hooks           = iat_hooks_.load(std::memory_order_relaxed);
            st.vram_budget_mb      = vram_budget_mb_.load(std::memory_order_relaxed);

            PrecompileUiRenderState ui{};
            ui.mode                  = PrecompileUiMode::BlockingGateA;
            ui.snap                  = snap;
            ui.display_total         = (std::max<uint64_t>)(peak_total, 1u);
            ui.display_done          = (snap.pending_total >= ui.display_total)
                ? 0u : (ui.display_total - snap.pending_total);
            ui.display_fallbacks     = (snap.fallback_uses >= base_fb) ? (snap.fallback_uses - base_fb) : 0u;
            ui.elapsed_sec           = elapsed_s;
            ui.alpha_scale           = 1.0f;
            ui.draw_loading_backdrop = !guest_blitted ||
                (!loading_snapshot_valid_ || loading_snapshot_draws_ <= 14u);

            draw_imgui_hud(st, &ui);
            t_sub2 = std::chrono::steady_clock::now();
            if (imgui_ready_) {
                if (ImDrawData* draw_data = ImGui::GetDrawData()) {
                    if (tick_idx == 0u && draw_data->Textures) {
                        uint32_t pending_tex_updates = 0u;
                        for (ImTextureData* tex : *draw_data->Textures) {
                            if (tex && tex->Status != ImTextureStatus_OK) {
                                ++pending_tex_updates;
                            }
                        }
                        if (pending_tex_updates > 0u) {
                            spdlog::warn("[PrecompileGate] ModeA tick 0 has {} ImGui texture(s) pending upload",
                                         pending_tex_updates);
                        }
                    }
                    ID3D12DescriptorHeap* heaps[1] = { srv_heap_ };
                    cmd->SetDescriptorHeaps(1, heaps);
                    ImGui_ImplDX12_RenderDrawData(draw_data, cmd);
                }
            }
            t_sub3 = std::chrono::steady_clock::now();

            frame_presented = sc.end_frame_and_present(frame_idx, 1u, do_cap, present_frame,
                                                       is_watchdog_witness ? "watchdog_witness" : "precompile_gate",
                                                       nullptr, do_cap ? cap_path.c_str() : nullptr);
            t_sub4 = std::chrono::steady_clock::now();
            if (do_cap && frame_presented) {
                std::error_code cap_ec;
                if (std::filesystem::exists(cap_path, cap_ec) && !cap_ec) {
                    if (is_watchdog_witness) {
                        spdlog::info("[Watchdog-Witness] png={}", cap_path);
                    } else {
                        ++precompile_capture_seq_;
                        took_initial_cap = true;
                        last_cap_tp = tick_t0;
                    }
                }
            }
        }

        // R3 Bloque 4: Wait for tick 0 GPU completion (flushes frame N-1 + displays loading screen & popup)
        // BEFORE arming Turbo workers so the Vice City loading screen & card are visibly on screen first.
        if (tick_idx == 0u && frame_presented) {
            const auto t_drain0 = std::chrono::steady_clock::now();
            sc.wait_all_frames();
            const auto t_wake0 = std::chrono::steady_clock::now();
            turbo_guard.arm();
            pipe.wake_workers_for_gate();
            const auto t_wake1 = std::chrono::steady_clock::now();
            auto ms = [](auto a, auto b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            spdlog::info(
                "[PrecompileGate] ModeA first_frame={:.1f}ms (begin={:.1f} imgui={:.1f} render_dd={:.1f} present={:.1f} drain={:.1f} wake={:.1f})",
                ms(gate_t0, t_wake1), ms(t_sub0, t_sub1), ms(t_sub1, t_sub2),
                ms(t_sub2, t_sub3), ms(t_sub3, t_sub4), ms(t_drain0, t_wake0), ms(t_wake0, t_wake1));
        } else if (tick_idx == 0u) {
            turbo_guard.arm();
            pipe.wake_workers_for_gate();
        }

        if (std::chrono::duration<double>(tick_t0 - last_log_tp).count() >= 15.0) {
            last_log_tp = tick_t0;
            const uint64_t done_disp = (snap.pending_total >= peak_total) ? 0u : (peak_total - snap.pending_total);
            const double pct = peak_total > 0u ? (100.0 * static_cast<double>(done_disp) / static_cast<double>(peak_total)) : 100.0;
            spdlog::info(
                "[PrecompileGate] ModeA progress elapsed={:.1f}s done={}/{} ({:.1f}%) pending={} (dxil={} var={}) active=st{}:0x{:016X} isa_blobs={}",
                elapsed_s, done_disp, peak_total, pct,
                snap.pending_total, snap.pending_dxil_jobs, snap.pending_variant_jobs,
                static_cast<unsigned>(snap.active_stage), snap.active_hash,
                snap.isa_persisted_blobs);
            pipe.wake_workers_for_gate();
        }

        if (exiting_now) {
            break;
        }

        ++tick_idx;
        // Target ~30 FPS (~33 ms/tick) so CPU stays >98% free for DXC compilation workers.
        const auto tick_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - tick_t0).count();
        if (tick_ms < 33) {
            Sleep(static_cast<DWORD>(33 - tick_ms));
        }
    }

    const double total_elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - gate_t0).count();
    spdlog::info(
        "[PrecompileGate] ModeA EXIT frame={} elapsed={:.1f}s drained={} pending={} (cold={} cache={} var={}) timed_out={} isa_blobs={} w3d_f={}",
        present_frame, total_elapsed, peak_total, snap.pending_total,
        snap.pending_dxil_jobs, snap.pending_cache_jobs, snap.pending_variant_jobs,
        timed_out ? 1 : 0, snap.isa_persisted_blobs, world3d_frames_seen_);

    // R3c Bloque 2: Strict one-shot lock — never re-enter Mode A in this session.
    mode_a_completed_ = true;
    spdlog::info("[PrecompileGate] ModeA one-shot lock ENGAGED (mode_a_completed=1); switching permanently to ModeB");
}

void Dx12BinkOverlay::shutdown() {
    mendoza::audio::set_loading_audio_mute(false);
    if (!initialized_) return;

    if (Dx12ContextManager::instance().device_lost_count() == 0u) {
        Dx12Swapchain::instance().wait_all_frames();
    }

    if (imgui_ready_) {
        ImGui_ImplDX12_Shutdown();
        if (Dx12Swapchain::instance().sdl_window()) {
            ImGui_ImplSDL3_Shutdown();
        }
        ImGui::DestroyContext();
        Dx12PrecompileUI::instance().reset_fonts();
        imgui_ready_ = false;
    }

    Dx12StageInspector::instance().shutdown();
    release_bink_textures();
    safe_release(loading_backdrop_snapshot_);
    loading_snapshot_valid_ = false;
    loading_snapshot_w_ = 0;
    loading_snapshot_h_ = 0;
    loading_snapshot_fmt_ = DXGI_FORMAT_UNKNOWN;
    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        safe_release(guest_blit_keepalive_[i]);
    }
    safe_release(guest_blit_pso_);
    safe_release(guest_blit_rs_);
    safe_release(bink_pso_);
    safe_release(bink_rs_);
    safe_release(srv_heap_);
    if (graceful_shutdown_event_) {
        CloseHandle(graceful_shutdown_event_);
        graceful_shutdown_event_ = nullptr;
    }
    initialized_ = false;
    spdlog::info("[Dx12BinkOverlay] Shutdown complete");
}

namespace {
std::filesystem::path resolve_overlay_log_dir() {
    char env_dir[MAX_PATH]{};
    if (GetEnvironmentVariableA("MENDOZA_LOG_DIR", env_dir, MAX_PATH) > 0 && env_dir[0] != '\0') {
        return std::filesystem::path(env_dir);
    }
    return std::filesystem::path("logs");
}
} // namespace

void Dx12BinkOverlay::ensure_graceful_shutdown_event() {
    if (graceful_shutdown_event_) return;
    wchar_t ev_name[128]{};
    swprintf_s(ev_name, L"Local\\MendozaGracefulShutdown_%lu", GetCurrentProcessId());
    graceful_shutdown_event_ = CreateEventW(nullptr, TRUE, FALSE, ev_name);
    if (!graceful_shutdown_event_) {
        spdlog::warn("[Dx12BinkOverlay] CreateEventW(MendozaGracefulShutdown) failed (err={})", GetLastError());
    }
}

bool Dx12BinkOverlay::check_graceful_shutdown_requested() {
    if (Dx12Swapchain::instance().quit_requested()) {
        return true;
    }
    if (!graceful_shutdown_event_) {
        ensure_graceful_shutdown_event();
    }
    if (graceful_shutdown_event_ && WaitForSingleObject(graceful_shutdown_event_, 0) == WAIT_OBJECT_0) {
        return true;
    }
    static uint64_t s_last_sig_check_ms = 0;
    const uint64_t now_ms = GetTickCount64();
    if (now_ms - s_last_sig_check_ms >= 200u) {
        s_last_sig_check_ms = now_ms;
        const std::filesystem::path sig_path = resolve_overlay_log_dir() / ".graceful_shutdown";
        if (mendoza::os::raw_get_file_attributes_w(sig_path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileW(sig_path.c_str());
            return true;
        }
    }
    return false;
}

void Dx12BinkOverlay::perform_graceful_shutdown_and_exit() {
    if (graceful_shutdown_started_.exchange(true, std::memory_order_acq_rel)) {
        return;
    }
    spdlog::info("[Mendoza] Graceful shutdown triggered - flushing pipeline library...");
    mendoza::audio::set_loading_audio_mute(false);
    if (mendoza::gpu::begin_gpu_shutdown()) {
        if (Dx12ContextManager::instance().device_lost_count() == 0u) {
            Dx12ContextManager::instance().wait_for_gpu_idle();
        }
        mendoza::gpu::shutdown_gpu_resources_from_present();
        if (!mendoza::gpu::Dx12PipelineManager::instance().wants_fast_exit()) {
            Dx12ContextManager::instance().shutdown();
        }
    }
    spdlog::info("[Mendoza] Goodbye.");
    if (auto lg = spdlog::default_logger()) {
        lg->flush();
    }
    if (mendoza::gpu::Dx12PipelineManager::instance().wants_fast_exit()) {
        spdlog::shutdown();
        std::fflush(nullptr);
        TerminateProcess(GetCurrentProcess(), 0);
    }
    ExitProcess(0);
}

void Dx12BinkOverlay::maybe_write_watchdog_heartbeat(bool mode_a_active,
                                                     uint64_t present_frame,
                                                     uint32_t dx12_draws,
                                                     bool in_3d_world) {
    const uint64_t now_ms = GetTickCount64();
    if (last_heartbeat_mono_ms_ != 0u && (now_ms - last_heartbeat_mono_ms_) < 2000u) {
        return;
    }
    last_heartbeat_mono_ms_ = now_ms;

    const auto& pipe = Dx12PipelineManager::instance();
    const auto snap = pipe.precompile_progress();
    const auto pstats = pipe.stats();
    const uint64_t completed_pso = pstats.pso_gfx_ready + pstats.pso_cs_ready + pstats.pso_mesh_ready;
    const uint64_t dev_lost = Dx12ContextManager::instance().device_lost_count();

    const bool cold_paused_only =
        !mode_a_active && snap.cold_dxc_throttled &&
        snap.pending_dxil_jobs > 0u && snap.inflight_cold_jobs == 0u;
    const uint64_t hb_pending_dxil = cold_paused_only ? 0ULL : snap.pending_dxil_jobs;
    const uint64_t hb_pending_pso = cold_paused_only
        ? (snap.pending_cache_jobs + snap.pending_variant_jobs)
        : snap.pending_total;
    const uint64_t hb_throttled_dxil = cold_paused_only ? snap.pending_dxil_jobs : 0ULL;

    char buf[512]{};
    const int len = std::snprintf(
        buf, sizeof(buf),
        "{\"pid\":%lu,\"ts_mono_ms\":%llu,\"mode_a_active\":%s,\"frame\":%llu,\"dx12_draws\":%u,"
        "\"in_3d_world\":%s,\"pending_pso\":%llu,\"pending_dxil\":%llu,\"throttled_dxil\":%llu,\"pending_var\":%llu,"
        "\"completed_pso\":%llu,\"completed_jobs\":%llu,\"dxil_ok\":%llu,\"device_lost\":%llu}\n",
        static_cast<unsigned long>(GetCurrentProcessId()),
        static_cast<unsigned long long>(now_ms),
        mode_a_active ? "true" : "false",
        static_cast<unsigned long long>(present_frame),
        dx12_draws,
        in_3d_world ? "true" : "false",
        static_cast<unsigned long long>(hb_pending_pso),
        static_cast<unsigned long long>(hb_pending_dxil),
        static_cast<unsigned long long>(hb_throttled_dxil),
        static_cast<unsigned long long>(snap.pending_variant_jobs),
        static_cast<unsigned long long>(completed_pso),
        static_cast<unsigned long long>(snap.completed_jobs),
        static_cast<unsigned long long>(pstats.dxil_ok),
        static_cast<unsigned long long>(dev_lost));
    if (len > 0) {
        const std::filesystem::path hb_path = resolve_overlay_log_dir() / "watchdog_heartbeat.json";
        pso_shared::atomic_write_file_w(hb_path, buf, static_cast<size_t>(len));
    }
}

bool Dx12BinkOverlay::consume_watchdog_capture_request(uint64_t present_frame, std::string& out_png_path) {
    const std::filesystem::path log_dir = resolve_overlay_log_dir();
    const std::filesystem::path req_path = log_dir / ".watchdog_capture_req";
    if (mendoza::os::raw_get_file_attributes_w(req_path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    DeleteFileW(req_path.c_str());
    const uint32_t seq = ++watchdog_witness_seq_;
    char fname[96]{};
    std::snprintf(fname, sizeof(fname), "watchdog_witness_%03u_f%llu.png",
                  seq, static_cast<unsigned long long>(present_frame));
    out_png_path = (log_dir / fname).string();
    return true;
}

} // namespace mendoza::gpu

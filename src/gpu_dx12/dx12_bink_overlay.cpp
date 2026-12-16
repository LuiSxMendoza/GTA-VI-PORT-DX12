// ============================================================================
//  Mendoza | GTA VI — Unified PresentX Pipeline (Bink2 4K YUV + ImGui DX12)
// ============================================================================

#include "dx12_bink_overlay.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_framedump.h"
#include "dx12_memory.h"
#include "dx12_resource_tracker.h"
#include "dx12_stage_inspector.h"
#include "dx12_swapchain.h"
#include "audio/bink_video_bridge.h"
#include "diagnostics/renderdoc_bridge.h"
#include "input/input_bridge.h"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_sdl3.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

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
    verify_enabled_ = env_flag("MENDOZA_VERIFY_BACKBUFFER", true);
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

        if (ev.type == SDL_EVENT_QUIT) {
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
    if (!initialized_ && !initialize()) {
        out_bink_active = false;
        out_guest_blitted = false;
        out_bink_w = 0;
        out_bink_h = 0;
        return false;
    }

    pump_sdl_events(present_frame);

    const double xinput_ms =
        static_cast<double>(mendoza::input::InputBridge::instance().last_poll_total_us()) * 1e-3;
    const auto exec_sub = Dx12CommandExecutor::instance().consume_frame_exec_batch_subtimes();
    const double exec_batch_ms = static_cast<double>(exec_sub.total_us) * 1e-3;
    const double exec_det_ms   = static_cast<double>(exec_sub.detile_us) * 1e-3;
    const double exec_wait_ms  = static_cast<double>(exec_sub.wait_us) * 1e-3;
    const double exec_dbuf_ms  = static_cast<double>(exec_sub.dirty_buf_us) * 1e-3;
    const double exec_ops_ms   = static_cast<double>(exec_sub.ops_us) * 1e-3;
    double bink_upload_ms = 0.0;

    auto& sc = Dx12Swapchain::instance();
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

    bool guest_blitted = false;
    if (!bink_drawn) {
        auto& si = Dx12StageInspector::instance();
        if (si.view_mode() != StageViewMode::Normal) {
            guest_blitted = si.render_view(cmd, sc.width(), sc.height());
        } else if (guest_present_va != 0) {
            guest_blitted = try_blit_guest_present(cmd, frame_idx, guest_present_va, sc.width(), sc.height(), dx12_draws);
        }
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
    const bool do_verify = should_capture_verify(present_frame, bink_drawn, bink_just_changed, st.dx12_draws);
    const char* tag = bink_drawn ? "bink2_4k" : (guest_blitted ? "guest_blit" : "imgui_hud");
    const auto pr_t0 = std::chrono::steady_clock::now();
    const bool presented = sc.end_frame_and_present(frame_idx, sync_interval_, do_verify, present_frame, tag);
    const auto pr_t1 = std::chrono::steady_clock::now();
    const double present_ms = std::chrono::duration<double, std::milli>(pr_t1 - pr_t0).count();

    auto flush_bink_perf = [&](uint64_t fnum) {
        if (bink_perf_samples_ == 0u) return;
        const double inv = 1.0 / static_cast<double>(bink_perf_samples_);
        spdlog::info(
            "[Bink2-Perf] frame={} samples={} avg_ms(xinput={:.2f} bink_upload={:.2f} exec_batch={:.2f}[det={:.2f} wait={:.2f} dbuf={:.2f} ops={:.2f}] present={:.2f}) fps={:.1f}",
            fnum, bink_perf_samples_,
            bink_perf_xinput_ms_ * inv,
            bink_perf_upload_ms_ * inv,
            bink_perf_exec_ms_ * inv,
            bink_perf_exec_det_ms_ * inv,
            bink_perf_exec_wait_ms_ * inv,
            bink_perf_exec_dbuf_ms_ * inv,
            bink_perf_exec_ops_ms_ * inv,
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
            world3d_perf_present_ms_ += present_ms;
            ++world3d_perf_samples_;
            if (world3d_perf_samples_ >= 15u || world3d_frames_seen_ == 1u) {
                const double inv = 1.0 / static_cast<double>(world3d_perf_samples_);
                const auto ms = Dx12MemoryManager::instance().get_stats();
                spdlog::info(
                    "[World3D-Perf] frame={} w3d_f={} draws={} samples={} avg_ms(exec_batch={:.2f}[det={:.2f} wait={:.2f} dbuf={:.2f} ops={:.2f}] present={:.2f}) fps={:.1f} up(ov={} stalls={} wraps={})",
                    present_frame, world3d_frames_seen_, st.dx12_draws, world3d_perf_samples_,
                    world3d_perf_exec_ms_ * inv,
                    world3d_perf_det_ms_ * inv,
                    world3d_perf_wait_ms_ * inv,
                    world3d_perf_dbuf_ms_ * inv,
                    world3d_perf_ops_ms_ * inv,
                    world3d_perf_present_ms_ * inv,
                    fps,
                    ms.upload_overflow_count, ms.upload_fence_stalls, ms.upload_wrap_count);
                world3d_perf_samples_    = 0;
                world3d_perf_exec_ms_    = 0.0;
                world3d_perf_det_ms_     = 0.0;
                world3d_perf_wait_ms_    = 0.0;
                world3d_perf_dbuf_ms_    = 0.0;
                world3d_perf_ops_ms_     = 0.0;
                world3d_perf_present_ms_ = 0.0;
            }
        } else if (exec_batch_ms >= 250.0 && world3d_slow_logs_ < 20u) {
            ++world3d_slow_logs_;
            const auto ms = Dx12MemoryManager::instance().get_stats();
            spdlog::info(
                "[World3D-SlowFrame] frame={} draws={} exec_batch={:.2f}[det={:.2f} wait={:.2f} dbuf={:.2f} ops={:.2f}] present={:.2f} fps={:.1f} up(ov={} stalls={} wraps={})",
                present_frame, st.dx12_draws,
                exec_batch_ms, exec_det_ms, exec_wait_ms, exec_dbuf_ms, exec_ops_ms,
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

void Dx12BinkOverlay::shutdown() {
    if (!initialized_) return;

    Dx12Swapchain::instance().wait_all_frames();

    if (imgui_ready_) {
        ImGui_ImplDX12_Shutdown();
        if (Dx12Swapchain::instance().sdl_window()) {
            ImGui_ImplSDL3_Shutdown();
        }
        ImGui::DestroyContext();
        imgui_ready_ = false;
    }

    Dx12StageInspector::instance().shutdown();
    release_bink_textures();
    for (uint32_t i = 0; i < kSlotsInFlight; ++i) {
        safe_release(guest_blit_keepalive_[i]);
    }
    safe_release(guest_blit_pso_);
    safe_release(guest_blit_rs_);
    safe_release(bink_pso_);
    safe_release(bink_rs_);
    safe_release(srv_heap_);
    initialized_ = false;
    spdlog::info("[Dx12BinkOverlay] Shutdown complete");
}

} // namespace mendoza::gpu

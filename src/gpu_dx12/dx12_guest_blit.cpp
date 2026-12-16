// ============================================================================
//  Mendoza | GTA VI — DX12 Guest PresentX Blit & ImGui HUD (M3)
// ============================================================================

#include "dx12_bink_overlay.h"

#include "dx12_context.h"
#include "dx12_resource_tracker.h"
#include "dx12_stage_inspector.h"
#include "input/input_bridge.h"

#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_sdl3.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>

namespace mendoza::gpu {

namespace {

template <typename T>
void safe_release(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

DXGI_FORMAT sanitize_guest_srv_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R11G11B10_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_UNORM:
        case DXGI_FORMAT_R32G32B32A32_FLOAT:
            return fmt;
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:     return DXGI_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:     return DXGI_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:  return DXGI_FORMAT_R10G10B10A2_UNORM;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: return DXGI_FORMAT_R16G16B16A16_FLOAT;
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: return DXGI_FORMAT_R32G32B32A32_FLOAT;
        default:                                return DXGI_FORMAT_UNKNOWN;
    }
}

} // namespace

bool Dx12BinkOverlay::try_blit_guest_present(ID3D12GraphicsCommandList* cmd,
                                             uint32_t frame_idx,
                                             uint64_t guest_va,
                                             uint32_t win_w,
                                             uint32_t win_h,
                                             uint32_t dx12_draws) {
    if (!cmd || !guest_blit_pso_ || !guest_blit_rs_ || !srv_heap_ || guest_va == 0 || frame_idx >= kSlotsInFlight) {
        return false;
    }
    auto& tracker = Dx12ResourceTracker::instance();
    ID3D12Resource* res = tracker.acquire_native_resource(guest_va, D3D12_RESOURCE_STATE_COMMON, false);
    if (!res) return false;

    const D3D12_RESOURCE_DESC rd = res->GetDesc();
    const DXGI_FORMAT srv_fmt = sanitize_guest_srv_format(rd.Format);
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || rd.SampleDesc.Count != 1 ||
        rd.Width == 0 || rd.Height == 0 || srv_fmt == DXGI_FORMAT_UNKNOWN) {
        res->Release();
        return false;
    }

    safe_release(guest_blit_keepalive_[frame_idx]);
    guest_blit_keepalive_[frame_idx] = res; // takes ownership of acquired AddRef

    const uint32_t slot = kGuestSrvBase + frame_idx;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu = srv_heap_->GetCPUDescriptorHandleForHeapStart();
    D3D12_GPU_DESCRIPTOR_HANDLE gpu = srv_heap_->GetGPUDescriptorHandleForHeapStart();
    cpu.ptr += static_cast<SIZE_T>(slot) * srv_stride_;
    gpu.ptr += static_cast<UINT64>(slot) * srv_stride_;

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = srv_fmt;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    Dx12ContextManager::instance().ctx().device->CreateShaderResourceView(res, &srv, cpu);

    const D3D12_RESOURCE_STATES prev_state = tracker.get_resource_state(guest_va);
    if (dx12_draws >= 500u) {
        static std::atomic<bool> s_world3d_logged{false};
        if (!s_world3d_logged.exchange(true, std::memory_order_acq_rel)) {
            spdlog::info("[Dx12World3D] present_rt va=0x{:X} {}x{} fmt={} srv_fmt={} state={}",
                         static_cast<unsigned long long>(guest_va),
                         static_cast<unsigned long long>(rd.Width),
                         rd.Height,
                         static_cast<uint32_t>(rd.Format),
                         static_cast<uint32_t>(srv_fmt),
                         static_cast<uint32_t>(prev_state));
        }
    }
    if (prev_state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = prev_state;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd->ResourceBarrier(1, &b);
    }

    const float win_aspect = static_cast<float>(win_w) / static_cast<float>((std::max<uint32_t>)(win_h, 1u));
    const float src_aspect = static_cast<float>(rd.Width) / static_cast<float>((std::max<uint32_t>)(rd.Height, 1u));
    float uv_const[4] = {1.0f, 1.0f, 0.0f, 0.0f};
    if (win_aspect > src_aspect) {
        uv_const[0] = win_aspect / src_aspect;
        uv_const[2] = 0.5f * (1.0f - uv_const[0]);
    } else if (win_aspect < src_aspect) {
        uv_const[1] = src_aspect / win_aspect;
        uv_const[3] = 0.5f * (1.0f - uv_const[1]);
    }

    ID3D12DescriptorHeap* heaps[1] = { srv_heap_ };
    cmd->SetDescriptorHeaps(1, heaps);
    cmd->SetGraphicsRootSignature(guest_blit_rs_);
    cmd->SetPipelineState(guest_blit_pso_);
    cmd->SetGraphicsRoot32BitConstants(0, 4, uv_const, 0);
    cmd->SetGraphicsRootDescriptorTable(1, gpu);
    cmd->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    cmd->DrawInstanced(3, 1, 0, 0);

    if (prev_state != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        b.Transition.StateAfter = prev_state;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd->ResourceBarrier(1, &b);
    }
    return true;
}

void Dx12BinkOverlay::draw_imgui_hud(const PresentOverlayStats& st) {
    if (!imgui_ready_) return;

    ImGui_ImplDX12_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    ImGui::NewFrame();

    if (show_overlay_) {
        const auto& ctx_mgr = Dx12ContextManager::instance();
        const auto& ctx = ctx_mgr.ctx();
        const uint64_t vram_used = ctx_mgr.query_vram_usage_mb();

        ImGui::SetNextWindowPos(ImVec2(14.0f, 14.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.78f);
        const ImGuiWindowFlags flags =
            ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;

        if (ImGui::Begin("Mendoza DX12 HUD", nullptr, flags)) {
            ImGui::TextColored(ImVec4(0.35f, 0.85f, 1.0f, 1.0f),
                               "Mendoza | GTA VI — DirectX 12 Native (M3)");
            ImGui::Separator();
            ImGui::Text("GPU: %s", ctx.adapter_name.c_str());
            ImGui::Text("Agility SDK: %u (%s) | EnhancedBarriers: %s | DRED: %s",
                        ctx.agility_sdk_version,
                        ctx.agility_dll_version.c_str(),
                        ctx.supports_enhanced_barriers ? "ON" : "OFF",
                        ctx.dred_enabled ? "ON" : "OFF");
            ImGui::Text("Frame: %llu | FPS: %.1f | Draws: %u (DX12: %u)",
                        static_cast<unsigned long long>(st.frame_count),
                        st.fps, st.draws, st.dx12_draws);
            ImGui::Text("Shaders DXIL: %u | PSOs: %u | InvDesc: %llu",
                        st.dxil_ok, st.dx12_pso,
                        static_cast<unsigned long long>(st.invalid_guest_descs));
            ImGui::Text("VRAM: %llu / %llu MB | D3D12 Debug Errors: %llu",
                        static_cast<unsigned long long>(vram_used),
                        static_cast<unsigned long long>(st.vram_budget_mb),
                        static_cast<unsigned long long>(ctx_mgr.debug_error_count()));
            {
                const char* mode_name = "Auto";
                if (st.bink_mode == 1u) mode_name = "ForceOff";
                else if (st.bink_mode == 2u) mode_name = "ForceOn";
                if (st.bink_suppressed_count > 0u) {
                    ImGui::Text("Bink2: %s | In-World TV suppressed (%ux%u) x%u",
                                mode_name, st.bink_suppressed_w, st.bink_suppressed_h,
                                st.bink_suppressed_count);
                } else {
                    ImGui::Text("Bink2: %s", mode_name);
                }
            }
            if (st.bink_active) {
                ImGui::TextColored(ImVec4(0.30f, 1.0f, 0.45f, 1.0f),
                                   "Bink2 Video: ACTIVE (%ux%u, seq=%llu)",
                                   st.bink_w, st.bink_h,
                                   static_cast<unsigned long long>(st.bink_decode_seq));
            } else if (st.guest_blitted) {
                ImGui::TextColored(ImVec4(0.30f, 1.0f, 0.45f, 1.0f),
                                   "PresentX: Guest ppResources[0] BLIT ACTIVE");
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.80f, 0.30f, 1.0f),
                                   "PresentX: Waiting for Bink2 / Guest RT");
            }
            const auto inp = mendoza::input::InputBridge::instance().snapshot();
            ImGui::Text("Input: %s [%s] | GI reads: %llu",
                        inp.source_label.c_str(),
                        inp.active_buttons_label.c_str(),
                        static_cast<unsigned long long>(inp.gameinput_reads));
            {
                const auto& si = Dx12StageInspector::instance();
                const StageViewMode vm = si.view_mode();
                ImGui::Separator();
                ImGui::TextColored(vm == StageViewMode::Normal
                                       ? ImVec4(0.75f, 0.85f, 0.95f, 1.0f)
                                       : ImVec4(0.30f, 1.0f, 0.85f, 1.0f),
                                   "F3 Stage View: %s | F4: Probe",
                                   stage_view_mode_name(vm));
                std::array<StageHudMetrics, kStageSlotCount> sm{};
                uint64_t pframe = 0;
                si.get_hud_metrics(sm, pframe);
                if (vm != StageViewMode::Normal || pframe > 0) {
                    for (size_t i = 0; i < kStageSlotCount; ++i) {
                        const auto& m = sm[i];
                        if (!m.valid && m.va == 0) continue;
                        if (m.has_cpu_stats) {
                            ImGui::Text("%-10s VA=0x%llX %ux%u fmt=%u w=%u nz=%.1f%% [%.3g..%.3g] nan=%llu",
                                        stage_slot_name(static_cast<StageSlot>(i)),
                                        static_cast<unsigned long long>(m.va),
                                        m.width, m.height, m.fmt, m.writes,
                                        m.non_clear_pct, m.min_val, m.max_val,
                                        static_cast<unsigned long long>(m.nan_count));
                        } else {
                            ImGui::Text("%-10s VA=0x%llX %ux%u fmt=%u w=%u real=%.0f%%",
                                        stage_slot_name(static_cast<StageSlot>(i)),
                                        static_cast<unsigned long long>(m.va),
                                        m.width, m.height, m.fmt, m.writes, m.real_pct);
                        }
                    }
                }
            }
        }
        ImGui::End();
    }

    ImGui::Render();
}

} // namespace mendoza::gpu

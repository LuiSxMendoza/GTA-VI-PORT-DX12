// ============================================================================
//  Mendoza | GTA VI — RenderPassGraph (v0.11 Ronda 1, Entregable 3)
//  1 solo frame 3D -> logs/render_pass_graph_f<frame>.json (+ PNGs clave).
//  Reutiliza la ruta de readback aislado del estilo Dx12FrameDump (copia con
//  fence propia) y el writer PNG compartido de dx12_swapchain.
// ============================================================================

#include "dx12_render_pass_graph.h"

#include "dx12_cmdlist_record.h"
#include "dx12_context.h"
#include "dx12_resource_tracker.h"
#include "dx12_stage_inspector.h"
#include "dx12_swapchain.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace mendoza::gpu {

namespace {

bool rpg_env_flag(const char* name) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return false;
    return v[0] == '1' || v[0] == 't' || v[0] == 'T' || v[0] == 'y' || v[0] == 'Y';
}

uint64_t rpg_env_u64(const char* name, uint64_t def_val) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return def_val;
    const unsigned long long parsed = std::strtoull(v, nullptr, 10);
    return parsed ? static_cast<uint64_t>(parsed) : def_val;
}

// Conversor FP16 -> float (reutilizado de dx12_framedump.cpp:44-65) para RTs HDR.
float rpg_half_to_float(uint16_t h) {
    const uint32_t sign = (static_cast<uint32_t>(h) & 0x8000u) << 16;
    const uint32_t exp  = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    uint32_t bits = 0;
    if (exp == 0) {
        if (mant == 0) {
            bits = sign;
        } else {
            float f = static_cast<float>(mant) / 1024.0f;
            f *= (1.0f / 16384.0f);
            return sign ? -f : f;
        }
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (mant << 13);
    } else {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }
    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

uint8_t rpg_float_to_u8(float v) {
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

float rpg_decode_f11(uint32_t v) {
    const uint32_t exp = (v >> 6) & 0x1Fu;
    const uint32_t mant = v & 0x3Fu;
    if (exp == 0) return static_cast<float>(mant) / 64.0f * (1.0f / 16384.0f);
    if (exp == 31) return 1.0f;
    const uint32_t bits = ((exp + 112u) << 23) | (mant << 17);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

float rpg_decode_f10(uint32_t v) {
    const uint32_t exp = (v >> 5) & 0x1Fu;
    const uint32_t mant = v & 0x1Fu;
    if (exp == 0) return static_cast<float>(mant) / 32.0f * (1.0f / 16384.0f);
    if (exp == 31) return 1.0f;
    const uint32_t bits = ((exp + 112u) << 23) | (mant << 18);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// Ruta absoluta de salida: misma resolucion que Dx12FrameDump::ensure_dump_dir
// (MENDOZA_LOG_DIR -> <modulo>/logs -> "logs"). Asi el JSON cae siempre en el
// repo aunque el CWD del proceso sea otro (G:\GTA VI\logs).
std::filesystem::path rpg_log_base() {
    char env_log_dir[MAX_PATH]{};
    if (GetEnvironmentVariableA("MENDOZA_LOG_DIR", env_log_dir, MAX_PATH) > 0 &&
        env_log_dir[0] != '\0') {
        return std::filesystem::path(env_log_dir);
    }
    HMODULE self_mod = nullptr;
    wchar_t mod_path[MAX_PATH * 2]{};
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&Dx12RenderPassGraph::instance),
                           &self_mod) &&
        self_mod &&
        GetModuleFileNameW(self_mod, mod_path, static_cast<DWORD>(std::size(mod_path))) > 0) {
        return std::filesystem::path(mod_path).parent_path() / "logs";
    }
    return std::filesystem::path("logs");
}

// Conversor de fila a RGBA8: subconjunto de formatos frecuentes de RT (el mismo
// criterio que dx12_framedump.cpp, incl. HDR FP16/F11F10F11). Formatos no
// soportados devuelven false y el muestreo de ese RT se omite.
bool rpg_convert_row(DXGI_FORMAT fmt, const uint8_t* src, uint32_t width, uint8_t* dst) {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UINT:
            std::memcpy(dst, src, static_cast<size_t>(width) * 4u);
            for (uint32_t x = 0; x < width; ++x) dst[x * 4u + 3u] = 255u;
            return true;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4u + 0u] = src[x * 4u + 2u];
                dst[x * 4u + 1u] = src[x * 4u + 1u];
                dst[x * 4u + 2u] = src[x * 4u + 0u];
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        case DXGI_FORMAT_R16G16B16A16_UNORM: {
            const auto* p = reinterpret_cast<const uint16_t*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4u + 0u] = static_cast<uint8_t>(p[x * 4u + 0u] >> 8);
                dst[x * 4u + 1u] = static_cast<uint8_t>(p[x * 4u + 1u] >> 8);
                dst[x * 4u + 2u] = static_cast<uint8_t>(p[x * 4u + 2u] >> 8);
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }
        case DXGI_FORMAT_R32G32B32A32_FLOAT: {
            const auto* p = reinterpret_cast<const float*>(src);
            auto f2u = [](float f) -> uint8_t {
                if (!(f > 0.0f)) return 0;
                if (f >= 1.0f) return 255;
                return static_cast<uint8_t>(f * 255.0f + 0.5f);
            };
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4u + 0u] = f2u(p[x * 4u + 0u]);
                dst[x * 4u + 1u] = f2u(p[x * 4u + 1u]);
                dst[x * 4u + 2u] = f2u(p[x * 4u + 2u]);
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }
        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_TYPELESS:
        case DXGI_FORMAT_A8_UNORM: {
            const bool is_float = (fmt == DXGI_FORMAT_R32_FLOAT || fmt == DXGI_FORMAT_R32_TYPELESS);
            for (uint32_t x = 0; x < width; ++x) {
                uint8_t g = 0;
                if (is_float) {
                    const float f = reinterpret_cast<const float*>(src)[x];
                    g = (f > 0.0f) ? static_cast<uint8_t>((std::min)(f, 1.0f) * 255.0f + 0.5f) : 0;
                } else {
                    g = src[x];
                }
                dst[x * 4u + 0u] = g;
                dst[x * 4u + 1u] = g;
                dst[x * 4u + 2u] = g;
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }
        case DXGI_FORMAT_R10G10B10A2_UNORM:
        case DXGI_FORMAT_R10G10B10A2_TYPELESS: {
            const auto* p = reinterpret_cast<const uint32_t*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t v = p[x];
                dst[x * 4u + 0u] = static_cast<uint8_t>(((v >> 0) & 0x3FFu) * 255u / 1023u);
                dst[x * 4u + 1u] = static_cast<uint8_t>(((v >> 10) & 0x3FFu) * 255u / 1023u);
                dst[x * 4u + 2u] = static_cast<uint8_t>(((v >> 20) & 0x3FFu) * 255u / 1023u);
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
            const auto* p = reinterpret_cast<const uint16_t*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4u + 0u] = rpg_float_to_u8(rpg_half_to_float(p[x * 4u + 0u]));
                dst[x * 4u + 1u] = rpg_float_to_u8(rpg_half_to_float(p[x * 4u + 1u]));
                dst[x * 4u + 2u] = rpg_float_to_u8(rpg_half_to_float(p[x * 4u + 2u]));
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }
        case DXGI_FORMAT_R11G11B10_FLOAT: {
            const auto* p = reinterpret_cast<const uint32_t*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t v = p[x];
                dst[x * 4u + 0u] = rpg_float_to_u8(rpg_decode_f11(v >> 0));
                dst[x * 4u + 1u] = rpg_float_to_u8(rpg_decode_f11(v >> 11));
                dst[x * 4u + 2u] = rpg_float_to_u8(rpg_decode_f10(v >> 22));
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }
        default:
            return false;
    }
}

// Readback aislado (sin tocar cmdlist del executor): copia textura -> READBACK.
bool rpg_readback_rgba8(ID3D12Resource* src_res, D3D12_RESOURCE_STATES cur_state,
                        std::vector<uint8_t>& out_rgba, uint32_t& out_w, uint32_t& out_h,
                        DXGI_FORMAT& out_fmt) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue || !src_res) return false;

    const D3D12_RESOURCE_DESC rd = src_res->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        rd.SampleDesc.Count != 1 || rd.Width == 0 || rd.Height == 0 ||
        rd.Width > 4096 || rd.Height > 4096) {
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0;
    UINT64 row_size = 0;
    UINT64 total_bytes = 0;
    ctx.device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &num_rows, &row_size, &total_bytes);
    if (total_bytes == 0 || total_bytes > (64ULL * 1024ULL * 1024ULL)) return false;

    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12GraphicsCommandList* cmd = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!evt) return false;
    struct Cleanup {
        ID3D12CommandAllocator* a = nullptr;
        ID3D12GraphicsCommandList* c = nullptr;
        ID3D12Fence* f = nullptr;
        HANDLE e = nullptr;
        ~Cleanup() {
            if (a) a->Release();
            if (c) c->Release();
            if (f) f->Release();
            if (e) CloseHandle(e);
        }
    } cleanup{alloc, cmd, fence, evt};

    if (FAILED(ctx.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&alloc))) ||
        FAILED(ctx.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, alloc, nullptr, IID_PPV_ARGS(&cmd))) ||
        FAILED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
        return false;
    }
    cleanup.a = alloc; cleanup.c = cmd; cleanup.f = fence;

    D3D12_HEAP_PROPERTIES rb_hp{};
    rb_hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rb_rd{};
    rb_rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rb_rd.Width = total_bytes;
    rb_rd.Height = 1;
    rb_rd.DepthOrArraySize = 1;
    rb_rd.MipLevels = 1;
    rb_rd.Format = DXGI_FORMAT_UNKNOWN;
    rb_rd.SampleDesc = {1, 0};
    rb_rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* rb = nullptr;
    if (FAILED(ctx.device->CreateCommittedResource(&rb_hp, D3D12_HEAP_FLAG_NONE, &rb_rd,
                                                   D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                   IID_PPV_ARGS(&rb))) || !rb) {
        return false;
    }

    auto barrier = [&](D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = src_res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = 0;
        cmd->ResourceBarrier(1, &b);
    };

    barrier(cur_state, D3D12_RESOURCE_STATE_COPY_SOURCE);

    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = rb;
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst_loc.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = src_res;
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src_loc.SubresourceIndex = 0;
    cmd->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    barrier(D3D12_RESOURCE_STATE_COPY_SOURCE, cur_state);

    bool ok = SUCCEEDED(cmd->Close());
    if (ok) {
        ID3D12CommandList* lists[1] = {cmd};
        ctx.direct_queue->ExecuteCommandLists(1, lists);
        ctx.direct_queue->Signal(fence, 1);
        if (fence->GetCompletedValue() < 1) {
            fence->SetEventOnCompletion(1, evt);
            WaitForSingleObject(evt, 5000);
        }
        void* mapped = nullptr;
        D3D12_RANGE rr{0, static_cast<SIZE_T>(total_bytes)};
        if (SUCCEEDED(rb->Map(0, &rr, &mapped)) && mapped) {
            out_w = static_cast<uint32_t>(rd.Width);
            out_h = rd.Height;
            out_fmt = rd.Format;
            out_rgba.assign(static_cast<size_t>(out_w) * out_h * 4u, 0);
            const auto* src_bytes = static_cast<const uint8_t*>(mapped);
            ok = true;
            for (uint32_t y = 0; y < out_h; ++y) {
                const uint8_t* src_row = src_bytes + fp.Offset +
                                         static_cast<size_t>(y) * fp.Footprint.RowPitch;
                uint8_t* dst_row = out_rgba.data() + static_cast<size_t>(y) * out_w * 4u;
                if (!rpg_convert_row(rd.Format, src_row, out_w, dst_row)) {
                    ok = false;
                    break;
                }
            }
            D3D12_RANGE wr{0, 0};
            rb->Unmap(0, &wr);
        } else {
            ok = false;
        }
    }
    rb->Release();
    return ok;
}

void rpg_compute_metrics(const std::vector<uint8_t>& rgba, uint32_t w, uint32_t h,
                         RpgRtSample& s) {
    s.width = w;
    s.height = h;
    s.total_px = static_cast<uint64_t>(w) * h;
    uint64_t nz = 0;
    double sr = 0.0, sg = 0.0, sb = 0.0;
    bool green = false;
    for (uint64_t i = 0; i < s.total_px; ++i) {
        const uint8_t r = rgba[i * 4u + 0u];
        const uint8_t g = rgba[i * 4u + 1u];
        const uint8_t b = rgba[i * 4u + 2u];
        if (r || g || b) ++nz;
        sr += r; sg += g; sb += b;
        if (r == 0 && g == 231 && b == 0) green = true;
    }
    s.nonzero_px = nz;
    s.nonzero_pct = s.total_px ? (100.0 * static_cast<double>(nz) / static_cast<double>(s.total_px)) : 0.0;
    if (s.total_px > 0) {
        s.mean_r = sr / static_cast<double>(s.total_px);
        s.mean_g = sg / static_cast<double>(s.total_px);
        s.mean_b = sb / static_cast<double>(s.total_px);
    }
    s.has_green231 = green;
    auto px = [&](uint32_t x, uint32_t y, uint32_t& R, uint32_t& G, uint32_t& B) {
        if (w == 0 || h == 0) return;
        x = (std::min)(x, w - 1u);
        y = (std::min)(y, h - 1u);
        const size_t off = (static_cast<size_t>(y) * w + x) * 4u;
        R = rgba[off + 0u]; G = rgba[off + 1u]; B = rgba[off + 2u];
    };
    px(0, 0, s.tl_r, s.tl_g, s.tl_b);
    px(w / 2u, h / 2u, s.ctr_r, s.ctr_g, s.ctr_b);
    px(w ? w - 1u : 0u, h ? h - 1u : 0u, s.br_r, s.br_g, s.br_b);
}

} // namespace

Dx12RenderPassGraph& Dx12RenderPassGraph::instance() {
    static Dx12RenderPassGraph inst;
    return inst;
}

bool Dx12RenderPassGraph::initialize() {
    if (initialized_) return true;
    enabled_.store(rpg_env_flag("MENDOZA_RENDERPASS_GRAPH"), std::memory_order_release);
    forced_frame_ = rpg_env_u64("MENDOZA_RENDERPASS_GRAPH_FRAME", 0);
    const uint64_t off = rpg_env_u64("MENDOZA_RENDERPASS_GRAPH_3D_OFFSET", 90);
    target_offset_ = static_cast<uint32_t>((std::min<uint64_t>)(off, 100000u));
    if (target_offset_ == 0) target_offset_ = 90;
    const uint64_t mm = rpg_env_u64("MENDOZA_RENDERPASS_GRAPH_MIN_MESH", 1);
    min_mesh_ = static_cast<uint32_t>((std::min<uint64_t>)(mm, 100000u));
    const uint64_t mrm = rpg_env_u64("MENDOZA_RENDERPASS_GRAPH_MIN_REAL_MESH", 0);
    min_real_mesh_ = static_cast<uint32_t>((std::min<uint64_t>)(mrm, 100000u));
    initialized_ = true;
    spdlog::info("[RenderPassGraph] Inicializado enabled={} forced_frame={} offset_3d={} min_mesh={} min_real_mesh={}",
                 enabled_.load(std::memory_order_relaxed),
                 static_cast<unsigned long long>(forced_frame_),
                 target_offset_, min_mesh_, min_real_mesh_);
    return true;
}

void Dx12RenderPassGraph::shutdown() {
    capturing_.store(false, std::memory_order_release);
    enabled_.store(false, std::memory_order_release);
    {
        std::lock_guard lk(mtx_);
        if (indirect_rb_buf_) {
            indirect_rb_buf_->Release();
            indirect_rb_buf_ = nullptr;
        }
        indirect_probes_.clear();
    }
    initialized_ = false;
}

bool Dx12RenderPassGraph::ensure_indirect_rb_locked() {
    if (indirect_rb_buf_) return true;
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return false;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = static_cast<UINT64>(kMaxIndirectProbes) * kIndirectSlotBytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc = {1, 0};
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(ctx.device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &rd,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&indirect_rb_buf_))) ||
        !indirect_rb_buf_) {
        return false;
    }
    indirect_rb_buf_->SetName(L"Mendoza_RpgIndirectReadback");
    return true;
}

void Dx12RenderPassGraph::probe_indirect_gpu(
    ID3D12GraphicsCommandList* cmd,
    uint64_t rt0_va, uint32_t rt0_w, uint32_t rt0_h, uint8_t num_rtvs,
    uint64_t pso_key, bool is_fallback, const char* exec_kind,
    uint32_t max_count,
    ID3D12Resource* nat_arg, uint64_t arg_off, bool arg_is_default,
    ID3D12Resource* nat_cnt, uint64_t cnt_off, bool cnt_is_default,
    uint64_t arg_va, uint64_t arg_base_va, uint64_t cnt_va,
    bool allow_uav, bool dirty_flag, bool gpu_written, bool in_dbuf_prog) {
    if (!capturing_.load(std::memory_order_relaxed) || !cmd || !nat_arg) return;
    std::lock_guard lk(mtx_);
    if (!capturing_.load(std::memory_order_relaxed)) return;
    if (indirect_probes_.size() >= kMaxIndirectProbes) return;
    // Reserve most slots for MRT/GBuf0 (num_rtvs >= 2) so early depth-only passes never starve GBuf0 probes.
    if (num_rtvs < 2u) {
        uint32_t non_mrt = 0u;
        for (const auto& ep : indirect_probes_) {
            if (ep.num_rtvs < 2u) ++non_mrt;
        }
        if (non_mrt >= kMaxNonMrtIndirectProbes) return;
    }
    if (!ensure_indirect_rb_locked()) return;

    const uint32_t slot = static_cast<uint32_t>(indirect_probes_.size());
    const uint64_t dst_off = static_cast<uint64_t>(slot) * kIndirectSlotBytes;

    auto barrier_buf = [&](ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (!res || before == after) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = res;
        b.Transition.StateBefore = before;
        b.Transition.StateAfter = after;
        b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd->ResourceBarrier(1, &b);
    };

    // Copy 4-byte GPU count if count buffer exists.
    if (nat_cnt) {
        if (cnt_is_default) {
            barrier_buf(nat_cnt, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        cmd->CopyBufferRegion(indirect_rb_buf_, dst_off, nat_cnt, cnt_off, 4ULL);
        if (cnt_is_default) {
            barrier_buf(nat_cnt, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }
    }

    // Copy first 16 bytes of argument buffer (up to 4 dwords).
    const D3D12_RESOURCE_DESC ad = nat_arg->GetDesc();
    const uint64_t avail = (arg_off < ad.Width) ? (ad.Width - arg_off) : 0ULL;
    const uint64_t copy_bytes = (std::min<uint64_t>)(16ULL, avail);
    if (copy_bytes > 0ULL) {
        if (arg_is_default) {
            barrier_buf(nat_arg, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_COPY_SOURCE);
        }
        cmd->CopyBufferRegion(indirect_rb_buf_, dst_off + 4ULL, nat_arg, arg_off, copy_bytes);
        if (arg_is_default) {
            barrier_buf(nat_arg, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        }
    }

    RpgIndirectProbeEntry e{};
    e.submit_idx    = submit_idx_.load(std::memory_order_relaxed);
    e.op_idx        = static_cast<uint32_t>(ops_.size());
    e.rt0_va        = rt0_va;
    e.rt0_w         = rt0_w;
    e.rt0_h         = rt0_h;
    e.num_rtvs      = num_rtvs;
    e.pso_key       = pso_key;
    e.is_fallback   = is_fallback;
    e.used_gpu_path = true;
    e.has_cnt_buf   = (nat_cnt != nullptr);
    e.max_count     = max_count;
    e.rb_slot       = slot;
    e.arg_va        = arg_va;
    e.arg_base_va   = arg_base_va;
    e.arg_off       = arg_off;
    e.cnt_va        = cnt_va;
    e.allow_uav     = allow_uav;
    e.dirty_flag    = dirty_flag;
    e.gpu_written   = gpu_written;
    e.in_dbuf_prog  = in_dbuf_prog;
    e.exec_kind     = exec_kind ? exec_kind : "UNKNOWN";
    indirect_probes_.push_back(std::move(e));
}

void Dx12RenderPassGraph::probe_indirect_cpu(
    uint64_t rt0_va, uint32_t rt0_w, uint32_t rt0_h, uint8_t num_rtvs,
    uint64_t pso_key, bool is_fallback, const char* exec_kind,
    uint32_t max_count, uint32_t cpu_count, const uint32_t arg_dwords[4]) {
    if (!capturing_.load(std::memory_order_relaxed)) return;
    std::lock_guard lk(mtx_);
    if (!capturing_.load(std::memory_order_relaxed)) return;
    if (indirect_probes_.size() >= kMaxIndirectProbes) return;
    if (num_rtvs < 2u) {
        uint32_t non_mrt = 0u;
        for (const auto& ep : indirect_probes_) {
            if (ep.num_rtvs < 2u) ++non_mrt;
        }
        if (non_mrt >= kMaxNonMrtIndirectProbes) return;
    }

    RpgIndirectProbeEntry e{};
    e.submit_idx    = submit_idx_.load(std::memory_order_relaxed);
    e.op_idx        = static_cast<uint32_t>(ops_.size());
    e.rt0_va        = rt0_va;
    e.rt0_w         = rt0_w;
    e.rt0_h         = rt0_h;
    e.num_rtvs      = num_rtvs;
    e.pso_key       = pso_key;
    e.is_fallback   = is_fallback;
    e.used_gpu_path = false;
    e.has_cnt_buf   = false;
    e.max_count     = max_count;
    e.cpu_count     = cpu_count;
    e.gpu_count     = cpu_count;
    if (arg_dwords) std::memcpy(e.arg_dwords, arg_dwords, sizeof(e.arg_dwords));
    e.exec_kind     = exec_kind ? exec_kind : "UNKNOWN";
    indirect_probes_.push_back(std::move(e));
}

void Dx12RenderPassGraph::on_frame_begin(uint64_t frame, uint32_t dx12_draws_prev,
                                         uint32_t mesh_dispatches_prev, uint64_t present_va,
                                         uint32_t real_mesh_dispatches_prev,
                                         bool bink_active) {
    if (!enabled_.load(std::memory_order_relaxed) ||
        completed_.load(std::memory_order_relaxed)) {
        return;
    }
    if (present_va != 0) present_va_.store(present_va, std::memory_order_release);

    bool should_capture = false;
    if (forced_frame_ != 0) {
        should_capture = (frame == forced_frame_);
    } else {
        const bool is_3d = (dx12_draws_prev >= 500u && mesh_dispatches_prev >= min_mesh_);
        if (is_3d) {
            ++consecutive_3d_;
            ++total_3d_frames_;
        } else {
            consecutive_3d_ = 0;
        }
        if (min_real_mesh_ > 0u) {
            // R2c trigger caliente: espera al menos target_offset_ frames 3D acumulados,
            // un frame real sin overlay Bink2 activo, y >= min_real_mesh_ mesh reales.
            should_capture = (!bink_active && is_3d &&
                              total_3d_frames_ >= target_offset_ &&
                              real_mesh_dispatches_prev >= min_real_mesh_);
        } else {
            should_capture = (!bink_active && consecutive_3d_ >= target_offset_);
        }
    }
    if (!should_capture) return;
    // R1b fix: no rearmar si ya hay captura en curso. El cierre llega en el
    // proximo PresentX (on_frame_end(frame-1)); rearmar aqui limpiaria ops_
    // cada frame y nunca se emitiria DONE (Captura abierta en cascada).
    {
        std::lock_guard lk(mtx_);
        if (capturing_.load(std::memory_order_relaxed)) return;
        ops_.clear();
        rt_candidates_.clear();
        indirect_probes_.clear();
    }
    submit_idx_.store(0, std::memory_order_relaxed);
    capture_frame_.store(frame, std::memory_order_release);
    pending_frame_ = frame; // destino cierre (solo log; ver capture_frame_)
    capturing_.store(true, std::memory_order_release);
    if (Dx12StageInspector::instance().probe_env_enabled()) {
        Dx12StageInspector::instance().arm_probe_for_frame(frame);
    }
    spdlog::info("[RenderPassGraph] Captura abierta frame={} (3d_consec={} 3d_total={} draws_prev={} mesh_prev={} real_mesh_prev={})",
                 static_cast<unsigned long long>(frame), consecutive_3d_, total_3d_frames_,
                 dx12_draws_prev, mesh_dispatches_prev, real_mesh_dispatches_prev);
}

void Dx12RenderPassGraph::on_submit_begin(uint32_t /*num_lists*/) {
    if (!capturing_.load(std::memory_order_relaxed)) return;
    submit_idx_.fetch_add(1, std::memory_order_relaxed);
}

void Dx12RenderPassGraph::on_submit_end() {}

std::string rpg_op_kind_name(const RecordedOp& op) {
    switch (op.kind) {
        case RecordedOpKind::ClearRtv: return "CLEAR_RTV";
        case RecordedOpKind::ClearDsv: return "CLEAR_DSV";
        case RecordedOpKind::DiscardResource: return "DISCARD_RESOURCE";
        case RecordedOpKind::CopyTextureRegion: return "COPY_TEXTURE_REGION";
        case RecordedOpKind::CopyResource: return "COPY_RESOURCE";
        case RecordedOpKind::Draw:
            return op.indexed ? "DRAW_INDEXED" : "DRAW";
        case RecordedOpKind::Dispatch: return "DISPATCH";
        case RecordedOpKind::DispatchMesh: return "DISPATCH_MESH";
        case RecordedOpKind::ExecuteIndirect: return "EXECUTE_INDIRECT";
        default: return "UNKNOWN";
    }
}

const char* rpg_topology_name(uint32_t topo) noexcept {
    switch (topo) {
        case 0u: return "UNDEFINED";
        case 1u: return "POINTLIST";
        case 2u: return "LINELIST";
        case 3u: return "LINESTRIP";
        case 4u: return "TRIANGLELIST";
        case 5u: return "TRIANGLESTRIP";
        case 6u: return "LINELIST_ADJ";
        case 7u: return "LINESTRIP_ADJ";
        case 8u: return "TRIANGLELIST_ADJ";
        case 9u: return "TRIANGLESTRIP_ADJ";
        case 17u: return "RECTLIST";
        default: return "UNKNOWN";
    }
}

void Dx12RenderPassGraph::record_op(const RecordedOp& op, const RpgOpRecord& rec_in) {
    if (!capturing_.load(std::memory_order_relaxed)) return;
    RpgOpRecord rec = rec_in;
    if (rec.kind.empty()) rec.kind = rpg_op_kind_name(op);
    rec.submit_idx = submit_idx_.load(std::memory_order_relaxed);

    const bool is_rectlist = (rec.topo == 17u);
    const uint64_t pva = present_va_.load(std::memory_order_relaxed);

    std::lock_guard lk(mtx_);
    const uint32_t op_idx = static_cast<uint32_t>(ops_.size());
    rec.op_idx = op_idx;

    auto note_rt = [&](uint64_t va, uint32_t w, uint32_t h, uint32_t fmt, bool from_clear) {
        if (va == 0) return;
        RtCandidate* found = nullptr;
        for (auto& c : rt_candidates_) {
            if (c.va == va) { found = &c; break; }
        }
        if (!found) {
            if (rt_candidates_.size() >= 512) return;
            rt_candidates_.push_back(RtCandidate{});
            found = &rt_candidates_.back();
            found->va = va;
            found->w = w;
            found->h = h;
            found->fmt = fmt;
            found->first_seg = rec.submit_idx * 100000u + op_idx;
            found->first_op_idx = op_idx;
            found->is_present = (pva != 0 && va == pva);
        } else {
            if (found->w == 0 && w > 0) found->w = w;
            if (found->h == 0 && h > 0) found->h = h;
            if (found->fmt == 0 && fmt != 0) found->fmt = fmt;
        }
        if (from_clear) found->from_clear = true;
        if (is_rectlist) found->from_rectlist = true;
        found->last_op_idx = op_idx;
    };

    if (op.kind == RecordedOpKind::ClearRtv || op.kind == RecordedOpKind::ClearDsv) {
        note_rt(rec.rt_va, rec.width, rec.height, rec.format, true);
    }
    for (uint8_t i = 0; i < rec.num_rtvs && i < 8u; ++i) {
        note_rt(rec.rt_vas[i], rec.rt_ws[i], rec.rt_hs[i], rec.rt_fmts[i], false);
    }
    if (rec.has_dsv) note_rt(rec.dsv_va, rec.dsv_w, rec.dsv_h, rec.dsv_fmt, false);
    if (op.kind == RecordedOpKind::DiscardResource && rec.res_is_rt) {
        note_rt(rec.res_va, rec.width, rec.height, rec.res_fmt, false);
    }
    if (op.kind == RecordedOpKind::CopyTextureRegion || op.kind == RecordedOpKind::CopyResource) {
        if (pva != 0 && rec.dst_va == pva) rec.is_present_rt = true;
        if (rec.executed) {
            if (rec.src_va != 0 && rec.src_w > 0 && rec.src_h > 0) {
                note_rt(rec.src_va, rec.src_w, rec.src_h, rec.src_fmt, false);
                for (auto& c : rt_candidates_) {
                    if (c.va == rec.src_va) { c.from_copy = true; break; }
                }
            }
            if (rec.dst_va != 0 && rec.dst_w > 0 && rec.dst_h > 0) {
                note_rt(rec.dst_va, rec.dst_w, rec.dst_h, rec.dst_fmt, false);
                for (auto& c : rt_candidates_) {
                    if (c.va == rec.dst_va) { c.from_copy = true; break; }
                }
            }
        }
    }

    ops_.push_back(std::move(rec));
}

void Dx12RenderPassGraph::on_copy_observed(bool is_texture_region, uint64_t src_va, uint64_t dst_va,
                                           uint32_t src_w, uint32_t src_h, uint32_t src_fmt,
                                           uint32_t dst_w, uint32_t dst_h, uint32_t dst_fmt) {
    if (!capturing_.load(std::memory_order_relaxed)) return;
    auto& tracker = Dx12ResourceTracker::instance();
    Dx12ResolvedResource srr{}, drr{};
    const bool src_prom = (src_va != 0) && tracker.resolve_va(src_va, srr) && srr.native_res != nullptr;
    const bool dst_prom = (dst_va != 0) && tracker.resolve_va(dst_va, drr) && drr.native_res != nullptr;
    const uint64_t pva = present_va_.load(std::memory_order_relaxed);

    RpgOpRecord rec{};
    rec.kind = is_texture_region ? "COPY_TEXTURE_REGION" : "COPY_RESOURCE";
    rec.src_va = src_va;
    rec.dst_va = dst_va;
    rec.src_w = src_w; rec.src_h = src_h; rec.src_fmt = src_fmt;
    rec.dst_w = dst_w; rec.dst_h = dst_h; rec.dst_fmt = dst_fmt;
    rec.src_gpu_promoted = src_prom;
    rec.dst_gpu_promoted = dst_prom;
    rec.is_present_rt = (pva != 0 && dst_va == pva);
    rec.executed = false; // observacion CPU-only en esta ronda (sin ejecucion GPU)
    rec.reason = "observed_cpu_only";

    RecordedOp dummy{};
    dummy.kind = is_texture_region ? RecordedOpKind::CopyTextureRegion : RecordedOpKind::CopyResource;
    record_op(dummy, rec);
}

void Dx12RenderPassGraph::on_frame_end(uint64_t frame, uint64_t present_va_arg) {
    if (!capturing_.load(std::memory_order_relaxed)) return;
    if (frame != capture_frame_.load(std::memory_order_relaxed)) return;
    // Detener la captura atómicamente y al instante (bajo candado) para que
    // ningún ExecuteCommandLists posterior pueda colarse en ops_ mientras se
    // hacen readbacks/escritura. present_va_arg = ppResources[0] de este PresentX.
    if (present_va_arg != 0) present_va_.store(present_va_arg, std::memory_order_release);
    const uint64_t pva = present_va_.load(std::memory_order_relaxed);

    std::vector<RpgOpRecord> ops;
    std::vector<RtCandidate> cands;
    std::vector<RpgIndirectProbeEntry> indirect_probes;
    ID3D12Resource* indirect_rb = nullptr;
    {
        std::lock_guard lk(mtx_);
        capturing_.store(false, std::memory_order_release);
        ops = std::move(ops_);
        ops_.clear();
        cands = rt_candidates_;
        indirect_probes = std::move(indirect_probes_);
        indirect_probes_.clear();
        indirect_rb = indirect_rb_buf_;
        if (indirect_rb) indirect_rb->AddRef();
    }

    // ── Muestreo: present_va_arg real, últimos RTs >= 1280, RECTLIST y CLEAR ──
    bool has_present_cand = false;
    if (pva != 0) {
        for (auto& c : cands) {
            if (c.va == pva) {
                c.is_present = true;
                has_present_cand = true;
            } else {
                c.is_present = false;
            }
        }
        if (!has_present_cand) {
            RtCandidate pc{};
            pc.va = pva;
            pc.is_present = true;
            pc.first_op_idx = ops.empty() ? 0u : static_cast<uint32_t>(ops.size());
            pc.last_op_idx = ops.empty() ? 0u : static_cast<uint32_t>(ops.size() - 1);
            cands.push_back(pc);
        }
    }

    std::stable_sort(cands.begin(), cands.end(), [](const RtCandidate& a, const RtCandidate& b) {
        return a.last_op_idx > b.last_op_idx;
    });

    // Tráfico de ops por RT (DISPATCH_MESH/EXECUTE_INDIRECT/DRAW) para priorizar cadena 3D.
    std::unordered_map<uint64_t, uint32_t> rt_traffic;
    for (const auto& o : ops) {
        const bool heavy = (o.kind == "DISPATCH_MESH" || o.kind == "EXECUTE_INDIRECT" ||
                            o.kind == "DRAW" || o.kind == "DRAW_INDEXED");
        if (!heavy) continue;
        for (uint8_t k = 0; k < o.num_rtvs && k < 8u; ++k) {
            if (o.rt_vas[k] != 0) ++rt_traffic[o.rt_vas[k]];
        }
    }
    auto traffic_of = [&](uint64_t va) -> uint32_t {
        auto it = rt_traffic.find(va);
        return it == rt_traffic.end() ? 0u : it->second;
    };

    std::vector<RtCandidate> prio;
    std::unordered_set<uint64_t> seen;
    auto push_cand = [&](const RtCandidate& c) {
        if (seen.insert(c.va).second) prio.push_back(c);
    };
    // Trafico de geometria pesada (DISPATCH_MESH / EXECUTE_INDIRECT) para priorizar G-Buffer.
    std::unordered_map<uint64_t, uint32_t> heavy_mesh_traffic;
    for (const auto& o : ops) {
        if (o.kind != "DISPATCH_MESH" && o.kind != "EXECUTE_INDIRECT") continue;
        for (uint8_t k = 0; k < o.num_rtvs && k < 8u; ++k) {
            if (o.rt_vas[k] != 0) ++heavy_mesh_traffic[o.rt_vas[k]];
        }
        if (o.has_dsv && o.dsv_va != 0) ++heavy_mesh_traffic[o.dsv_va];
    }
    auto mesh_traffic_of = [&](uint64_t va) -> uint32_t {
        auto it = heavy_mesh_traffic.find(va);
        return it == heavy_mesh_traffic.end() ? 0u : it->second;
    };

    // Bloque 4: priorizacion estructural obligatoria al inicio de rt_samples (cap 32).
    // (a) Top RTs de DispatchMesh / ExecuteIndirect (GBuf0/GBuf1/GBuf2/Depth), acotando
    //     shadow maps secundarios para no desplazar COPY_RESOURCE ni la cadena final hacia Present.
    std::vector<const RtCandidate*> by_mesh;
    {
        for (const auto& c : cands) {
            if (mesh_traffic_of(c.va) > 0u) by_mesh.push_back(&c);
        }
        std::stable_sort(by_mesh.begin(), by_mesh.end(),
                         [&](const RtCandidate* a, const RtCandidate* b) {
                             const bool a_hd = (a->w >= 1280u);
                             const bool b_hd = (b->w >= 1280u);
                             if (a_hd != b_hd) return a_hd;
                             return mesh_traffic_of(a->va) > mesh_traffic_of(b->va);
                         });
        uint32_t added_mesh = 0u;
        for (const RtCandidate* c : by_mesh) {
            if (added_mesh >= 10u) break;
            const size_t before = prio.size();
            push_cand(*c);
            if (prio.size() > before) ++added_mesh;
        }
    }
    // (b) Participantes de COPY_RESOURCE / COPY_TEXTURE_REGION GPU->GPU (hasta 8).
    {
        uint32_t added_copy = 0u;
        for (const auto& c : cands) {
            if (!c.from_copy) continue;
            if (added_copy >= 8u) break;
            const size_t before = prio.size();
            push_cand(c);
            if (prio.size() > before) ++added_copy;
        }
    }
    // (c) Cadena final hacia present_src_va: Present, Post0/Post1 (R10G10B10A2/RGBA), SceneColor HDR y UI4K.
    for (const auto& c : cands) {
        if (c.is_present) push_cand(c);
    }
    for (const auto& c : cands) {
        if (c.w >= 1280u && (c.fmt == 9u || c.fmt == 10u || c.fmt == 23u || c.fmt == 24u ||
                             c.fmt == 26u || c.fmt == 27u || c.fmt == 28u || c.fmt == 29u || c.fmt == 87u)) {
            push_cand(c);
        }
    }
    for (const auto& c : cands) {
        if (c.w >= 1280u) push_cand(c);
    }
    // Rellenar slots restantes con el resto de geometria/shadow maps.
    for (const RtCandidate* c : by_mesh) push_cand(*c);
    // Resto por trafico 3D general, rectlist y clears.
    {
        std::vector<const RtCandidate*> by_traffic;
        for (const auto& c : cands) {
            if (seen.find(c.va) == seen.end() && traffic_of(c.va) > 0u) {
                by_traffic.push_back(&c);
            }
        }
        std::stable_sort(by_traffic.begin(), by_traffic.end(),
                         [&](const RtCandidate* a, const RtCandidate* b) {
                             return traffic_of(a->va) > traffic_of(b->va);
                         });
        for (const RtCandidate* c : by_traffic) push_cand(*c);
    }
    for (const auto& c : cands) {
        if (c.from_rectlist) push_cand(c);
    }
    for (const auto& c : cands) {
        if (c.from_clear) push_cand(c);
    }
    for (const auto& c : cands) push_cand(c);
    if (prio.size() > 32) prio.resize(32);

    const auto& ctx = Dx12ContextManager::instance().ctx();
    auto& tracker = Dx12ResourceTracker::instance();

    // Esperar a que direct_queue drene todo el frame antes de leer RTs.
    if (ctx.valid && ctx.device && ctx.direct_queue) {
        ID3D12Fence* wait_fence = nullptr;
        HANDLE wait_evt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (wait_evt &&
            SUCCEEDED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&wait_fence))) &&
            wait_fence) {
            if (SUCCEEDED(ctx.direct_queue->Signal(wait_fence, 1)) &&
                wait_fence->GetCompletedValue() < 1) {
                if (SUCCEEDED(wait_fence->SetEventOnCompletion(1, wait_evt))) {
                    WaitForSingleObject(wait_evt, 5000);
                }
            }
            wait_fence->Release();
        }
        if (wait_evt) CloseHandle(wait_evt);
    }

    // Tras el fence GPU anterior, leer los conteos ExecuteIndirect capturados en indirect_rb.
    uint32_t gbuf0_ind_total = 0;
    uint32_t gbuf0_ind_nonzero = 0;
    uint32_t gbuf0_ind_max_gpu_cnt = 0;
    if (indirect_rb && !indirect_probes.empty()) {
        void* mapped = nullptr;
        const SIZE_T map_bytes = static_cast<SIZE_T>(kMaxIndirectProbes) * kIndirectSlotBytes;
        D3D12_RANGE rr{0, map_bytes};
        if (SUCCEEDED(indirect_rb->Map(0, &rr, &mapped)) && mapped) {
            const auto* base = static_cast<const uint8_t*>(mapped);
            for (auto& e : indirect_probes) {
                if (e.used_gpu_path && e.rb_slot < kMaxIndirectProbes) {
                    const uint8_t* slot_ptr = base + static_cast<size_t>(e.rb_slot) * kIndirectSlotBytes;
                    if (e.has_cnt_buf) {
                        std::memcpy(&e.gpu_count, slot_ptr, sizeof(uint32_t));
                    } else {
                        e.gpu_count = e.max_count;
                    }
                    std::memcpy(e.arg_dwords, slot_ptr + 4u, sizeof(e.arg_dwords));
                }
            }
            D3D12_RANGE wr{0, 0};
            indirect_rb->Unmap(0, &wr);
        }
    }
    if (indirect_rb) {
        indirect_rb->Release();
        indirect_rb = nullptr;
    }
    // Determinar GBuf0 principal: RT0 con num_rtvs >= 2 y mayor trafico de ExecuteIndirect/DispatchMesh
    // medido estrictamente en pases MRT (evitando confundir con RTs single-target como SceneColor).
    uint64_t detected_gbuf0_va = 0;
    {
        std::unordered_map<uint64_t, uint32_t> mrt_ind_cnt;
        for (const auto& e : indirect_probes) {
            if (e.num_rtvs >= 2u && e.rt0_va != 0) {
                ++mrt_ind_cnt[e.rt0_va];
            }
        }
        uint32_t best_cnt = 0;
        for (const auto& [va, cnt] : mrt_ind_cnt) {
            if (cnt > best_cnt) {
                best_cnt = cnt;
                detected_gbuf0_va = va;
            }
        }
        if (detected_gbuf0_va == 0) {
            std::unordered_map<uint64_t, uint32_t> mrt_mesh_cnt;
            for (const auto& o : ops) {
                if (o.num_rtvs >= 2u && o.rt_vas[0] != 0 &&
                    (o.kind == "DISPATCH_MESH" || o.kind == "EXECUTE_INDIRECT")) {
                    ++mrt_mesh_cnt[o.rt_vas[0]];
                }
            }
            for (const auto& [va, cnt] : mrt_mesh_cnt) {
                if (cnt > best_cnt) {
                    best_cnt = cnt;
                    detected_gbuf0_va = va;
                }
            }
        }
    }
    for (const auto& e : indirect_probes) {
        const bool is_gbuf0 = (detected_gbuf0_va != 0 && e.rt0_va == detected_gbuf0_va) ||
                              (detected_gbuf0_va == 0 && e.num_rtvs >= 2u && e.rt0_w == 2560u && e.rt0_h == 1440u);
        if (is_gbuf0) {
            ++gbuf0_ind_total;
            if (e.gpu_count > 0u) ++gbuf0_ind_nonzero;
            if (e.gpu_count > gbuf0_ind_max_gpu_cnt) gbuf0_ind_max_gpu_cnt = e.gpu_count;
        }
    }

    const std::filesystem::path log_base = rpg_log_base();
    std::filesystem::path dump_dir = log_base /
        ("render_pass_graph_f" + std::to_string(frame));
    std::error_code ec;
    std::filesystem::create_directories(dump_dir, ec);

    std::vector<RpgRtSample> samples;
    uint32_t png_count = 0;
    for (const auto& c : prio) {
        RpgRtSample s{};
        s.va = c.va;
        s.width = c.w;
        s.height = c.h;
        s.fmt = c.fmt;
        // first_op / last_op legibles (first_op_idx fijado al crear la entrada).
        {
            char buf[96]{};
            std::snprintf(buf, sizeof(buf), "op%u", c.first_op_idx);
            s.first_op = buf;
            std::snprintf(buf, sizeof(buf), "op%u", c.last_op_idx);
            s.last_op = buf;
            s.is_present = c.is_present;
        }
        // Intentar readback; cap <= 24 PNGs para cubrir todas las etapas estructurales.
        ID3D12Resource* nat = nullptr;
        Dx12ResolvedResource rr{};
        if (ctx.valid && ctx.device && tracker.resolve_va(c.va, rr) && rr.base_va == c.va) {
            nat = tracker.acquire_native_resource(c.va, tracker.get_resource_state(c.va), false);
        }
        if (nat) {
            const auto cur_state = tracker.get_resource_state(c.va);
            std::vector<uint8_t> rgba;
            uint32_t w = 0, h = 0;
            DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
            if (rpg_readback_rgba8(nat, cur_state, rgba, w, h, fmt)) {
                rpg_compute_metrics(rgba, w, h, s);
                s.fmt = static_cast<uint32_t>(fmt);
                if (png_count < 32) {
                    char fname[160]{};
                    std::snprintf(fname, sizeof(fname), "rt_0x%llx_%ux%u.png",
                                  static_cast<unsigned long long>(c.va), w, h);
                    const std::string full = (dump_dir / fname).string();
                    if (write_rgba8_png(full, rgba.data(), w, h, w * 4u)) {
                        s.png_file = fname;
                        ++png_count;
                    }
                }
            }
            nat->Release();
        }
        samples.push_back(std::move(s));
    }

    // ── JSON ──
    const std::filesystem::path json_fs =
        log_base / ("render_pass_graph_f" + std::to_string(frame) + ".json");
    const std::string json_path = json_fs.string();
    uint64_t draws_total = 0;
    for (const auto& o : ops) {
        if (o.kind == "DRAW" || o.kind == "DRAW_INDEXED" ||
            o.kind == "DISPATCH_MESH" || o.kind == "EXECUTE_INDIRECT") {
            ++draws_total;
        }
    }
    {
        auto jd = [](double v) -> double {
            return (v == v && v != std::numeric_limits<double>::infinity() &&
                    v != -std::numeric_limits<double>::infinity()) ? v : 0.0;
        };
        std::ofstream j(json_fs, std::ios::trunc);
        if (j) {
            j << "{\n";
            j << "  \"frame\": " << frame << ",\n";
            j << "  \"present_src_va\": " << pva << ",\n";
            j << "  \"present_va\": " << pva << ",\n";
            j << "  \"ops_total\": " << ops.size() << ",\n";
            j << "  \"draws_total\": " << draws_total << ",\n";
            j << "  \"rts_sampled\": " << samples.size() << ",\n";
            j << "  \"ops\": [\n";
            for (size_t i = 0; i < ops.size(); ++i) {
                const auto& o = ops[i];
                j << "    {\"submit_idx\":" << o.submit_idx
                  << ",\"op_idx\":" << o.op_idx
                  << ",\"kind\":\"" << o.kind << "\""
                  << ",\"executed\":" << (o.executed ? "true" : "false");
                if (!o.reason.empty()) j << ",\"reason\":\"" << o.reason << "\"";
                if (o.kind == "CLEAR_RTV" || o.kind == "CLEAR_DSV") {
                    j << ",\"rt_va\":" << o.rt_va
                      << ",\"format\":" << o.format
                      << ",\"rd_format\":" << o.rd_format
                      << ",\"view_format\":" << o.view_format
                      << ",\"rd_flags\":" << o.rd_flags
                      << ",\"width\":" << o.width << ",\"height\":" << o.height
                      << ",\"num_rects\":" << o.num_rects;
                    if (o.kind == "CLEAR_RTV") {
                        j << ",\"clear_color\":[" << jd(o.clear_color[0]) << "," << jd(o.clear_color[1])
                          << "," << jd(o.clear_color[2]) << "," << jd(o.clear_color[3]) << "]";
                    } else {
                        j << ",\"depth\":" << jd(o.clear_depth);
                    }
                }
                if (o.kind == "DISCARD_RESOURCE") {
                    j << ",\"res_va\":" << o.res_va << ",\"format\":" << o.res_fmt
                      << ",\"width\":" << o.width << ",\"height\":" << o.height
                      << ",\"is_rt\":" << (o.res_is_rt ? "true" : "false")
                      << ",\"has_region\":" << (o.has_region ? "true" : "false");
                }
                if (o.kind == "COPY_TEXTURE_REGION" || o.kind == "COPY_RESOURCE") {
                    j << ",\"src_va\":" << o.src_va << ",\"dst_va\":" << o.dst_va
                      << ",\"src_wxh\":[" << o.src_w << "," << o.src_h << "]"
                      << ",\"dst_wxh\":[" << o.dst_w << "," << o.dst_h << "]"
                      << ",\"src_fmt\":" << o.src_fmt << ",\"dst_fmt\":" << o.dst_fmt
                      << ",\"src_gpu_promoted\":" << (o.src_gpu_promoted ? "true" : "false")
                      << ",\"dst_gpu_promoted\":" << (o.dst_gpu_promoted ? "true" : "false")
                      << ",\"is_present_rt\":" << (o.is_present_rt ? "true" : "false");
                }
                if (o.pso_key != 0 || o.num_rtvs > 0 || o.has_dsv) {
                    j << ",\"pso_key\":\"0x" << std::hex << o.pso_key << std::dec << "\""
                      << ",\"vs_hash\":\"0x" << std::hex << o.vs_hash << std::dec << "\""
                      << ",\"ms_hash\":\"0x" << std::hex << o.ms_hash << std::dec << "\""
                      << ",\"ps_hash\":\"0x" << std::hex << o.ps_hash << std::dec << "\""
                      << ",\"cs_hash\":\"0x" << std::hex << o.cs_hash << std::dec << "\""
                      << ",\"is_fallback\":" << (o.is_fallback ? "true" : "false")
                      << ",\"topology\":\"" << o.topo_name << "\""
                      << ",\"topo\":" << o.topo
                      << ",\"vertex_count\":" << o.vertex_count
                      << ",\"index_count\":" << o.index_count
                      << ",\"instance_count\":" << o.instance_count
                      << ",\"cull_mode\":" << o.cull_mode
                      << ",\"blend_enable_rt0\":" << (o.blend_enable_rt0 ? "true" : "false")
                      << ",\"depth_enable\":" << (o.depth_enable ? "true" : "false")
                      << ",\"depth_write\":" << (o.depth_write ? "true" : "false")
                      << ",\"stencil_enable\":" << (o.stencil_enable ? "true" : "false")
                      << ",\"stencil_read_mask\":" << o.stencil_read_mask
                      << ",\"stencil_write_mask\":" << o.stencil_write_mask
                      << ",\"stencil_func\":" << o.stencil_func
                      << ",\"stencil_front_ops\":[" << o.stencil_front_fail << "," << o.stencil_front_depth_fail << "," << o.stencil_front_pass << "]"
                      << ",\"stencil_ref\":" << o.stencil_ref;
                    if (o.blend_enable_rt0) {
                        j << ",\"blend\":[" << o.blend_src << "," << o.blend_dst << "," << o.blend_op << "]";
                    }
                    j << ",\"rtvs\":[";
                    for (uint8_t k = 0; k < o.num_rtvs && k < 8u; ++k) {
                        if (k) j << ",";
                        j << "{\"va\":" << o.rt_vas[k] << ",\"fmt\":" << o.rt_fmts[k]
                          << ",\"w\":" << o.rt_ws[k] << ",\"h\":" << o.rt_hs[k] << "}";
                    }
                    j << "]";
                    if (o.has_dsv) {
                        j << ",\"dsv\":{\"va\":" << o.dsv_va << ",\"fmt\":" << o.dsv_fmt
                          << ",\"w\":" << o.dsv_w << ",\"h\":" << o.dsv_h << "}";
                    }
                    if (o.has_vp) {
                        j << ",\"viewport\":[" << jd(o.vp_x) << "," << jd(o.vp_y) << "," << jd(o.vp_w)
                          << "," << jd(o.vp_h) << "," << jd(o.vp_min) << "," << jd(o.vp_max) << "]";
                    }
                    if (o.has_sc) {
                        j << ",\"scissor\":[" << o.sc_left << "," << o.sc_top << ","
                          << o.sc_right << "," << o.sc_bottom << "]";
                    }
                    // inputs SRV hacia ppResources[0]: se marca si algun rt_va previo
                    // coincide con los rtvs de esta op (paso anterior de la cadena).
                    (void)pva;
                }
                j << "}";
                if (i + 1 < ops.size()) j << ",";
                j << "\n";
            }
            j << "  ],\n";
            j << "  \"rt_samples\": [\n";
            for (size_t i = 0; i < samples.size(); ++i) {
                const auto& s = samples[i];
                j << "    {\"va\":" << s.va << ",\"width\":" << s.width
                  << ",\"height\":" << s.height << ",\"fmt\":" << s.fmt
                  << ",\"nonzero_px\":" << s.nonzero_px << ",\"total_px\":" << s.total_px
                  << ",\"nonzero_pct\":" << jd(s.nonzero_pct)
                  << ",\"mean_rgb\":[" << jd(s.mean_r) << "," << jd(s.mean_g) << "," << jd(s.mean_b) << "]"
                  << ",\"tl\":[" << s.tl_r << "," << s.tl_g << "," << s.tl_b << "]"
                  << ",\"center\":[" << s.ctr_r << "," << s.ctr_g << "," << s.ctr_b << "]"
                  << ",\"br\":[" << s.br_r << "," << s.br_g << "," << s.br_b << "]"
                  << ",\"has_green231\":" << (s.has_green231 ? "true" : "false")
                  << ",\"png\":\"" << s.png_file << "\""
                  << ",\"first_op\":\"" << s.first_op << "\""
                  << ",\"last_op\":\"" << s.last_op << "\""
                  << ",\"is_present\":" << (s.is_present ? "true" : "false") << "}";
                if (i + 1 < samples.size()) j << ",";
                j << "\n";
            }
            j << "  ],\n";
            j << "  \"indirect_gbuf0_summary\": {\"gbuf0_va\":" << detected_gbuf0_va
              << ",\"probed_total\":" << indirect_probes.size()
              << ",\"gbuf0_calls\":" << gbuf0_ind_total
              << ",\"gbuf0_gpu_count_gt0\":" << gbuf0_ind_nonzero
              << ",\"gbuf0_max_gpu_count\":" << gbuf0_ind_max_gpu_cnt << "},\n";
            j << "  \"indirect_probes\": [\n";
            for (size_t i = 0; i < indirect_probes.size(); ++i) {
                const auto& e = indirect_probes[i];
                j << "    {\"submit_idx\":" << e.submit_idx
                  << ",\"op_idx\":" << e.op_idx
                  << ",\"exec_kind\":\"" << e.exec_kind << "\""
                  << ",\"rt0_va\":" << e.rt0_va
                  << ",\"rt0_wxh\":[" << e.rt0_w << "," << e.rt0_h << "]"
                  << ",\"num_rtvs\":" << static_cast<uint32_t>(e.num_rtvs)
                  << ",\"pso_key\":\"0x" << std::hex << e.pso_key << std::dec << "\""
                  << ",\"is_fallback\":" << (e.is_fallback ? "true" : "false")
                  << ",\"used_gpu_path\":" << (e.used_gpu_path ? "true" : "false")
                  << ",\"has_cnt_buf\":" << (e.has_cnt_buf ? "true" : "false")
                  << ",\"max_count\":" << e.max_count
                  << ",\"gpu_count\":" << e.gpu_count
                  << ",\"arg_va\":\"0x" << std::hex << e.arg_va << std::dec << "\""
                  << ",\"arg_base_va\":\"0x" << std::hex << e.arg_base_va << std::dec << "\""
                  << ",\"arg_off\":" << e.arg_off
                  << ",\"cnt_va\":\"0x" << std::hex << e.cnt_va << std::dec << "\""
                  << ",\"allow_uav\":" << (e.allow_uav ? "true" : "false")
                  << ",\"dirty_flag\":" << (e.dirty_flag ? "true" : "false")
                  << ",\"gpu_written\":" << (e.gpu_written ? "true" : "false")
                  << ",\"in_dbuf_prog\":" << (e.in_dbuf_prog ? "true" : "false")
                  << ",\"arg_dwords\":[" << e.arg_dwords[0] << "," << e.arg_dwords[1]
                  << "," << e.arg_dwords[2] << "," << e.arg_dwords[3] << "]}";
                if (i + 1 < indirect_probes.size()) j << ",";
                j << "\n";
            }
            j << "  ]\n";
            j << "}\n";
            j.flush();
            j.close();
        }
    }

    completed_.store(true, std::memory_order_release);
    spdlog::info("[RenderPassGraph] DONE frame={} ops={} draws={} rts_sampled={} ind_gbuf0={}/{} max_gpu_cnt={} json={}",
                 static_cast<unsigned long long>(frame), ops.size(), draws_total,
                 samples.size(), gbuf0_ind_nonzero, gbuf0_ind_total, gbuf0_ind_max_gpu_cnt, json_path);
    if (auto lg = spdlog::default_logger()) lg->flush();
}

} // namespace mendoza::gpu

// ============================================================================
//  Mendoza | GTA VI — Native DX12 FrameDump & Pass Inspector (M3 — Hito D)
// ============================================================================

#include "dx12_framedump.h"

#include "dx12_context.h"
#include "dx12_swapchain.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace mendoza::gpu {

// Declared in dx12_swapchain.cpp
bool write_rgba8_png(const std::string& path,
                     const uint8_t* rgba,
                     uint32_t width,
                     uint32_t height,
                     uint32_t row_pitch_bytes);

namespace {

bool read_env_enabled(const char* name) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return false;
    return v[0] == '1' || v[0] == 't' || v[0] == 'T' || v[0] == 'y' || v[0] == 'Y';
}

uint64_t read_env_u64(const char* name, uint64_t def_val) {
    const char* v = std::getenv(name);
    if (!v || v[0] == '\0') return def_val;
    return std::strtoull(v, nullptr, 10);
}

float half_to_float(uint16_t h) {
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

uint8_t float_to_u8(float v) {
    if (!std::isfinite(v) || v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    return static_cast<uint8_t>(v * 255.0f + 0.5f);
}

float decode_f11(uint32_t v) {
    const uint32_t exp = (v >> 6) & 0x1Fu;
    const uint32_t mant = v & 0x3Fu;
    if (exp == 0) return static_cast<float>(mant) / 64.0f * (1.0f / 16384.0f);
    if (exp == 31) return 1.0f;
    const uint32_t bits = ((exp + 112u) << 23) | (mant << 17);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

float decode_f10(uint32_t v) {
    const uint32_t exp = (v >> 5) & 0x1Fu;
    const uint32_t mant = v & 0x1Fu;
    if (exp == 0) return static_cast<float>(mant) / 32.0f * (1.0f / 16384.0f);
    if (exp == 31) return 1.0f;
    const uint32_t bits = ((exp + 112u) << 23) | (mant << 18);
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

bool convert_row_to_rgba8(DXGI_FORMAT fmt,
                          const uint8_t* src,
                          uint32_t width,
                          uint8_t* dst) {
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

        case DXGI_FORMAT_R11G11B10_FLOAT: {
            const auto* p = reinterpret_cast<const uint32_t*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                const uint32_t v = p[x];
                dst[x * 4u + 0u] = float_to_u8(decode_f11(v & 0x7FFu));
                dst[x * 4u + 1u] = float_to_u8(decode_f11((v >> 11) & 0x7FFu));
                dst[x * 4u + 2u] = float_to_u8(decode_f10((v >> 22) & 0x3FFu));
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }

        case DXGI_FORMAT_R16G16B16A16_FLOAT:
        case DXGI_FORMAT_R16G16B16A16_TYPELESS: {
            const auto* p = reinterpret_cast<const uint16_t*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4u + 0u] = float_to_u8(half_to_float(p[x * 4u + 0u]));
                dst[x * 4u + 1u] = float_to_u8(half_to_float(p[x * 4u + 1u]));
                dst[x * 4u + 2u] = float_to_u8(half_to_float(p[x * 4u + 2u]));
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }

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

        case DXGI_FORMAT_R32G32B32A32_FLOAT:
        case DXGI_FORMAT_R32G32B32A32_TYPELESS: {
            const auto* p = reinterpret_cast<const float*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                dst[x * 4u + 0u] = float_to_u8(p[x * 4u + 0u]);
                dst[x * 4u + 1u] = float_to_u8(p[x * 4u + 1u]);
                dst[x * 4u + 2u] = float_to_u8(p[x * 4u + 2u]);
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }

        case DXGI_FORMAT_R32_FLOAT:
        case DXGI_FORMAT_R32_TYPELESS: {
            const auto* p = reinterpret_cast<const float*>(src);
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t g = float_to_u8(p[x]);
                dst[x * 4u + 0u] = g;
                dst[x * 4u + 1u] = g;
                dst[x * 4u + 2u] = g;
                dst[x * 4u + 3u] = 255u;
            }
            return true;
        }

        case DXGI_FORMAT_R8_UNORM:
        case DXGI_FORMAT_R8_TYPELESS:
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t g = src[x];
                dst[x * 4u + 0u] = g;
                dst[x * 4u + 1u] = g;
                dst[x * 4u + 2u] = g;
                dst[x * 4u + 3u] = 255u;
            }
            return true;

        default:
            return false;
    }
}

void compute_rgba_metrics(const std::vector<uint8_t>& rgba,
                          uint32_t width,
                          uint32_t height,
                          FrameDumpPassRecord& rec) {
    const uint64_t total = static_cast<uint64_t>(width) * height;
    rec.width = width;
    rec.height = height;
    rec.total_px = total;
    if (total == 0 || rgba.size() < total * 4u) return;

    uint64_t nz = 0;
    double sr = 0.0, sg = 0.0, sb = 0.0;
    for (uint64_t i = 0; i < total; ++i) {
        const uint8_t r = rgba[i * 4u + 0u];
        const uint8_t g = rgba[i * 4u + 1u];
        const uint8_t b = rgba[i * 4u + 2u];
        if ((r | g | b) != 0u) ++nz;
        sr += r;
        sg += g;
        sb += b;
    }
    rec.nonzero_px  = nz;
    rec.nonzero_pct = (100.0 * static_cast<double>(nz)) / static_cast<double>(total);
    rec.mean_r      = sr / static_cast<double>(total);
    rec.mean_g      = sg / static_cast<double>(total);
    rec.mean_b      = sb / static_cast<double>(total);
}

std::string json_escape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c == '\n') out += "\\n";
        else out += c;
    }
    return out;
}

} // namespace

Dx12FrameDump& Dx12FrameDump::instance() {
    static Dx12FrameDump inst;
    return inst;
}

bool Dx12FrameDump::initialize() {
    if (initialized_.load(std::memory_order_acquire)) return true;

    const bool en = read_env_enabled("MENDOZA_FRAMEDUMP");
    enabled_.store(en, std::memory_order_release);
    target_frame_ = read_env_u64("MENDOZA_FRAMEDUMP_FRAME", 0);
    min_draws_    = static_cast<uint32_t>(read_env_u64("MENDOZA_FRAMEDUMP_MIN_DRAWS", 0));

    if (!en) {
        initialized_.store(true, std::memory_order_release);
        return true;
    }

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue) {
        enabled_.store(false, std::memory_order_release);
        return false;
    }

    if (FAILED(ctx.device->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&copy_alloc_))) ||
        !copy_alloc_) {
        enabled_.store(false, std::memory_order_release);
        return false;
    }
    copy_alloc_->SetName(L"Mendoza_FrameDump_Alloc");

    if (FAILED(ctx.device->CreateCommandList(
            0, D3D12_COMMAND_LIST_TYPE_DIRECT, copy_alloc_, nullptr,
            IID_PPV_ARGS(&copy_cmd_))) ||
        !copy_cmd_) {
        copy_alloc_->Release();
        copy_alloc_ = nullptr;
        enabled_.store(false, std::memory_order_release);
        return false;
    }
    copy_cmd_->SetName(L"Mendoza_FrameDump_CmdList");
    copy_cmd_->Close();

    if (FAILED(ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&copy_fence_))) ||
        !copy_fence_) {
        copy_cmd_->Release();
        copy_cmd_ = nullptr;
        copy_alloc_->Release();
        copy_alloc_ = nullptr;
        enabled_.store(false, std::memory_order_release);
        return false;
    }
    copy_fence_->SetName(L"Mendoza_FrameDump_Fence");
    copy_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    initialized_.store(true, std::memory_order_release);
    spdlog::info("[Dx12FrameDump] Enabled (MENDOZA_FRAMEDUMP=1, target_frame={}, min_draws={}, max_pass_pngs={})",
                 target_frame_, min_draws_, kMaxPassPngs);
    return true;
}

void Dx12FrameDump::shutdown() {
    if (!initialized_.exchange(false, std::memory_order_acq_rel)) return;
    enabled_.store(false, std::memory_order_release);
    capturing_passes_.store(false, std::memory_order_release);

    std::lock_guard lk(mtx_);
    if (copy_cmd_) {
        copy_cmd_->Release();
        copy_cmd_ = nullptr;
    }
    if (copy_alloc_) {
        copy_alloc_->Release();
        copy_alloc_ = nullptr;
    }
    if (copy_fence_) {
        copy_fence_->Release();
        copy_fence_ = nullptr;
    }
    if (copy_event_) {
        CloseHandle(copy_event_);
        copy_event_ = nullptr;
    }
}

void Dx12FrameDump::on_frame_begin(uint64_t frame) {
    if (!enabled_.load(std::memory_order_acquire) || completed_.load(std::memory_order_acquire)) {
        capturing_passes_.store(false, std::memory_order_release);
        return;
    }

    // on_frame_begin(frame) runs inside PresentX(frame), so arming here captures
    // ExecuteCommandLists belonging to next_frame = frame + 1.
    const uint64_t next_frame = frame + 1;
    const bool arm = (target_frame_ == 0)
        ? (next_frame >= 300)
        : (next_frame == target_frame_);
    active_frame_ = next_frame;
    capturing_passes_.store(arm, std::memory_order_release);
}

bool Dx12FrameDump::ensure_dump_dir(uint64_t frame) {
    if (!dump_dir_.empty()) return true;
    std::filesystem::path log_base;
    char env_log_dir[MAX_PATH]{};
    if (GetEnvironmentVariableA("MENDOZA_LOG_DIR", env_log_dir, MAX_PATH) > 0 &&
        env_log_dir[0] != '\0') {
        log_base = std::filesystem::path(env_log_dir);
    } else {
        HMODULE self_mod = nullptr;
        wchar_t mod_path[MAX_PATH * 2]{};
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(&Dx12FrameDump::instance),
                               &self_mod) &&
            self_mod &&
            GetModuleFileNameW(self_mod, mod_path, static_cast<DWORD>(std::size(mod_path))) > 0) {
            log_base = std::filesystem::path(mod_path).parent_path() / "logs";
        } else {
            log_base = std::filesystem::path("logs");
        }
    }
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "framedump_dx12_f%llu",
                  static_cast<unsigned long long>(frame));
    dump_dir_ = log_base / buf;
    std::error_code ec;
    std::filesystem::create_directories(dump_dir_, ec);
    return !ec;
}

bool Dx12FrameDump::readback_texture_to_rgba8(ID3D12Resource* src_res,
                                              D3D12_RESOURCE_STATES current_state,
                                              std::vector<uint8_t>& out_rgba,
                                              uint32_t& out_w,
                                              uint32_t& out_h,
                                              DXGI_FORMAT& out_fmt) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || !ctx.direct_queue || !src_res || !copy_cmd_ || !copy_alloc_) {
        return false;
    }

    const D3D12_RESOURCE_DESC rd = src_res->GetDesc();
    if (rd.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D ||
        rd.SampleDesc.Count != 1 ||
        rd.Width == 0 || rd.Height == 0 ||
        rd.Width > 4096 || rd.Height > 4096) {
        return false;
    }

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT num_rows = 0;
    UINT64 row_size = 0;
    UINT64 total_bytes = 0;
    ctx.device->GetCopyableFootprints(&rd, 0, 1, 0, &fp, &num_rows, &row_size, &total_bytes);
    if (total_bytes == 0 || total_bytes > (64ULL * 1024ULL * 1024ULL)) {
        return false;
    }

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
    if (FAILED(ctx.device->CreateCommittedResource(
            &rb_hp, D3D12_HEAP_FLAG_NONE, &rb_rd,
            D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb))) || !rb) {
        return false;
    }

    if (FAILED(copy_alloc_->Reset()) || FAILED(copy_cmd_->Reset(copy_alloc_, nullptr))) {
        rb->Release();
        return false;
    }

    if (current_state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = src_res;
        b.Transition.StateBefore = current_state;
        b.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.Subresource = 0;
        copy_cmd_->ResourceBarrier(1, &b);
    }

    D3D12_TEXTURE_COPY_LOCATION dst_loc{};
    dst_loc.pResource = rb;
    dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst_loc.PlacedFootprint = fp;

    D3D12_TEXTURE_COPY_LOCATION src_loc{};
    src_loc.pResource = src_res;
    src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src_loc.SubresourceIndex = 0;

    copy_cmd_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

    if (current_state != D3D12_RESOURCE_STATE_COPY_SOURCE) {
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition.pResource = src_res;
        b.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        b.Transition.StateAfter = current_state;
        b.Transition.Subresource = 0;
        copy_cmd_->ResourceBarrier(1, &b);
    }

    if (FAILED(copy_cmd_->Close())) {
        rb->Release();
        return false;
    }

    ID3D12CommandList* lists[1] = { copy_cmd_ };
    ctx.direct_queue->ExecuteCommandLists(1, lists);
    const uint64_t wait_val = fence_val_++;
    ctx.direct_queue->Signal(copy_fence_, wait_val);
    if (copy_fence_->GetCompletedValue() < wait_val) {
        copy_fence_->SetEventOnCompletion(wait_val, copy_event_);
        WaitForSingleObject(copy_event_, 5000);
    }

    void* mapped = nullptr;
    D3D12_RANGE rr{0, static_cast<SIZE_T>(total_bytes)};
    bool converted = false;
    if (SUCCEEDED(rb->Map(0, &rr, &mapped)) && mapped) {
        out_w = static_cast<uint32_t>(rd.Width);
        out_h = rd.Height;
        out_fmt = rd.Format;
        out_rgba.resize(static_cast<size_t>(out_w) * out_h * 4u, 0);

        const auto* src_bytes = static_cast<const uint8_t*>(mapped);
        converted = true;
        for (uint32_t y = 0; y < out_h; ++y) {
            const uint8_t* src_row = src_bytes + fp.Offset +
                                     static_cast<size_t>(y) * fp.Footprint.RowPitch;
            uint8_t* dst_row = out_rgba.data() + static_cast<size_t>(y) * out_w * 4u;
            if (!convert_row_to_rgba8(rd.Format, src_row, out_w, dst_row)) {
                converted = false;
                break;
            }
        }
        D3D12_RANGE wr{0, 0};
        rb->Unmap(0, &wr);
    }

    rb->Release();
    return converted;
}

bool Dx12FrameDump::capture_texture_pass(const char* kind,
                                         uint64_t pso_key,
                                         bool is_fallback,
                                         uint32_t vtx_count,
                                         uint64_t rt_va,
                                         ID3D12Resource* rt_res,
                                         D3D12_RESOURCE_STATES current_state) {
    if (!enabled_.load(std::memory_order_acquire) ||
        !capturing_passes_.load(std::memory_order_acquire) ||
        completed_.load(std::memory_order_acquire)) {
        return false;
    }

    std::lock_guard lk(mtx_);
    if (passes_.size() >= kMaxPassPngs) return false;
    if (!ensure_dump_dir(active_frame_ ? active_frame_ : 1u)) return false;

    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    if (!readback_texture_to_rgba8(rt_res, current_state, rgba, w, h, fmt)) {
        return false;
    }

    FrameDumpPassRecord rec{};
    rec.pass_idx    = static_cast<uint32_t>(passes_.size());
    rec.kind        = kind ? kind : "DRAW";
    rec.pso_key     = pso_key;
    rec.is_fallback = is_fallback;
    rec.vtx_count   = vtx_count;
    rec.rt_va       = rt_va;
    rec.dxgi_format = static_cast<uint32_t>(fmt);
    compute_rgba_metrics(rgba, w, h, rec);

    char fname[128]{};
    std::snprintf(fname, sizeof(fname), "pass_%03u_%s_%ux%u.png",
                  rec.pass_idx, rec.kind.c_str(), w, h);
    const std::string full_path = (dump_dir_ / fname).string();
    if (write_rgba8_png(full_path, rgba.data(), w, h, w * 4u)) {
        rec.png_file = fname;
        ++pngs_written_;
        if (rec.nonzero_px > 0) ++nonzero_pngs_;
    }

    passes_.push_back(std::move(rec));
    return true;
}

bool Dx12FrameDump::finalize_present_bb(uint64_t frame,
                                        const char* source_label,
                                        ID3D12Resource* bb_res,
                                        D3D12_RESOURCE_STATES current_state,
                                        uint32_t dx12_draws,
                                        uint32_t dxil_ok,
                                        uint32_t dx12_pso,
                                        uint64_t invalid_guest_descs) {
    if (!enabled_.load(std::memory_order_acquire) || completed_.load(std::memory_order_acquire)) {
        return false;
    }

    const uint64_t auto_ceiling = (min_draws_ > 0u) ? 3500u : 900u;
    const bool should_finalize = (target_frame_ != 0)
        ? (frame == target_frame_)
        : (!passes_.empty() || frame >= auto_ceiling);
    if (!should_finalize) return false;

    std::lock_guard lk(mtx_);
    if (completed_.load(std::memory_order_acquire)) return false;
    if (!ensure_dump_dir(frame)) return false;

    std::vector<uint8_t> rgba;
    uint32_t w = 0, h = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_UNKNOWN;
    if (bb_res && readback_texture_to_rgba8(bb_res, current_state, rgba, w, h, fmt)) {
        present_bb_ = {};
        present_bb_.pass_idx    = static_cast<uint32_t>(passes_.size());
        present_bb_.kind        = "PRESENT_BB";
        present_bb_.dxgi_format = static_cast<uint32_t>(fmt);
        compute_rgba_metrics(rgba, w, h, present_bb_);
        char fname[128]{};
        std::snprintf(fname, sizeof(fname), "PRESENT_BB_%ux%u.png", w, h);
        const std::string full_path = (dump_dir_ / fname).string();
        if (write_rgba8_png(full_path, rgba.data(), w, h, w * 4u)) {
            present_bb_.png_file = fname;
            ++pngs_written_;
            if (present_bb_.nonzero_px > 0) ++nonzero_pngs_;
        }
        present_bb_nz_ = present_bb_.nonzero_px;
        has_present_bb_ = true;
    }

    active_frame_ = frame;
    const bool ok = write_passes_json_locked(
        frame, source_label ? source_label : "swapchain",
        dx12_draws, dxil_ok, dx12_pso, invalid_guest_descs);

    completed_.store(true, std::memory_order_release);
    capturing_passes_.store(false, std::memory_order_release);

    spdlog::info("[Dx12FrameDump] Captured frame={} -> {} (passes={}, pngs={}, nonzero_pngs={}, PRESENT_BB_nz={})",
                 frame, passes_json_path_, passes_.size(), pngs_written_,
                 nonzero_pngs_, present_bb_nz_);
    return ok;
}

bool Dx12FrameDump::write_passes_json_locked(uint64_t frame,
                                             const char* present_source,
                                             uint32_t dx12_draws,
                                             uint32_t dxil_ok,
                                             uint32_t dx12_pso,
                                             uint64_t invalid_guest_descs) {
    passes_json_path_ = (dump_dir_ / "passes.json").string();
    std::ofstream ofs(passes_json_path_, std::ios::trunc);
    if (!ofs) return false;

    ofs << std::fixed << std::setprecision(3);
    ofs << "{\n";
    ofs << "  \"frame\": " << frame << ",\n";
    ofs << "  \"present_source\": \"" << json_escape(present_source) << "\",\n";
    ofs << "  \"dx12_draws\": " << dx12_draws << ",\n";
    ofs << "  \"dxil_ok\": " << dxil_ok << ",\n";
    ofs << "  \"dx12_pso\": " << dx12_pso << ",\n";
    ofs << "  \"invalid_guest_desc_count\": " << invalid_guest_descs << ",\n";
    ofs << "  \"passes\": [\n";
    for (size_t i = 0; i < passes_.size(); ++i) {
        const auto& p = passes_[i];
        ofs << "    {\n";
        ofs << "      \"pass_idx\": " << p.pass_idx << ",\n";
        ofs << "      \"kind\": \"" << json_escape(p.kind) << "\",\n";
        ofs << "      \"pso_key\": \"0x" << std::hex << p.pso_key << std::dec << "\",\n";
        ofs << "      \"is_fallback\": " << (p.is_fallback ? "true" : "false") << ",\n";
        ofs << "      \"vtx_count\": " << p.vtx_count << ",\n";
        ofs << "      \"rt_va\": \"0x" << std::hex << p.rt_va << std::dec << "\",\n";
        ofs << "      \"width\": " << p.width << ",\n";
        ofs << "      \"height\": " << p.height << ",\n";
        ofs << "      \"dxgi_format\": " << p.dxgi_format << ",\n";
        ofs << "      \"nonzero_px\": " << p.nonzero_px << ",\n";
        ofs << "      \"total_px\": " << p.total_px << ",\n";
        ofs << "      \"nonzero_pct\": " << p.nonzero_pct << ",\n";
        ofs << "      \"mean_rgb\": [" << p.mean_r << ", " << p.mean_g << ", " << p.mean_b << "],\n";
        ofs << "      \"png_file\": \"" << json_escape(p.png_file) << "\"\n";
        ofs << "    }" << (i + 1 < passes_.size() ? "," : "") << "\n";
    }
    ofs << "  ],\n";
    ofs << "  \"present_bb\": {\n";
    ofs << "    \"captured\": " << (has_present_bb_ ? "true" : "false") << ",\n";
    ofs << "    \"width\": " << present_bb_.width << ",\n";
    ofs << "    \"height\": " << present_bb_.height << ",\n";
    ofs << "    \"dxgi_format\": " << present_bb_.dxgi_format << ",\n";
    ofs << "    \"nonzero_px\": " << present_bb_.nonzero_px << ",\n";
    ofs << "    \"total_px\": " << present_bb_.total_px << ",\n";
    ofs << "    \"nonzero_pct\": " << present_bb_.nonzero_pct << ",\n";
    ofs << "    \"mean_rgb\": [" << present_bb_.mean_r << ", " << present_bb_.mean_g << ", " << present_bb_.mean_b << "],\n";
    ofs << "    \"png_file\": \"" << json_escape(present_bb_.png_file) << "\"\n";
    ofs << "  }\n";
    ofs << "}\n";
    return true;
}

FrameDumpSummary Dx12FrameDump::summary() const {
    std::lock_guard lk(mtx_);
    FrameDumpSummary s{};
    s.enabled          = enabled_.load(std::memory_order_relaxed);
    s.completed        = completed_.load(std::memory_order_relaxed);
    s.captured_frame   = active_frame_;
    s.passes_recorded  = static_cast<uint32_t>(passes_.size());
    s.pngs_written     = pngs_written_;
    s.nonzero_pngs     = nonzero_pngs_;
    s.present_bb_nz    = present_bb_nz_;
    s.dump_dir         = dump_dir_.string();
    s.passes_json_path = passes_json_path_;
    return s;
}

} // namespace mendoza::gpu

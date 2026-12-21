// ============================================================================
//  Mendoza | GTA VI — DXGI Swapchain & SDL3 Window Manager (M1)
// ============================================================================

#include "dx12_swapchain.h"

#include "dx12_context.h"
#include "diagnostics/mendoza_icon_rgba.h"
#include "diagnostics/renderdoc_bridge.h"
#include "input/input_bridge.h"
#include "os_vfs/runtime_config.h"

#include <SDL3/SDL.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace mendoza::gpu {

namespace {

template <typename T>
void safe_release(T*& ptr) {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

uint32_t crc32_update(uint32_t crc, const uint8_t* data, size_t len) {
    static uint32_t table[256];
    static std::once_flag once;
    std::call_once(once, [] {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) {
                c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            }
            table[i] = c;
        }
    });
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        c = table[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

void append_be32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void append_png_chunk(std::vector<uint8_t>& out, const char type[4],
                      const uint8_t* data, size_t len) {
    append_be32(out, static_cast<uint32_t>(len));
    const size_t type_pos = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0 && data) {
        out.insert(out.end(), data, data + len);
    }
    const uint32_t crc = crc32_update(0, out.data() + type_pos, 4 + len);
    append_be32(out, crc);
}

uint32_t align_up_u32(uint32_t val, uint32_t alignment) {
    return (val + alignment - 1u) & ~(alignment - 1u);
}

} // namespace

bool write_rgba8_png(const std::string& path,
                     const uint8_t* rgba,
                     uint32_t width,
                     uint32_t height,
                     uint32_t row_pitch_bytes) {
    if (!rgba || width == 0 || height == 0 || row_pitch_bytes < width * 4u) {
        return false;
    }

    std::error_code ec;
    std::filesystem::path fspath(path);
    if (fspath.has_parent_path()) {
        std::filesystem::create_directories(fspath.parent_path(), ec);
    }

    // Build raw filtered scanlines (filter=0 per row)
    const size_t row_bytes = static_cast<size_t>(width) * 4u;
    const size_t raw_size = static_cast<size_t>(height) * (1u + row_bytes);

    // Emit valid zlib stream (RFC 1950) using uncompressed DEFLATE stored blocks (<= 65535 B each)
    std::vector<uint8_t> zlib_data;
    zlib_data.reserve(raw_size + (raw_size / 65535u + 2u) * 5u + 16u);
    zlib_data.push_back(0x78); // CMF: deflate, 32K window
    zlib_data.push_back(0x01); // FLG: no dict, check bits

    uint32_t s1 = 1;
    uint32_t s2 = 0;

    std::vector<uint8_t> raw_buf;
    raw_buf.reserve(raw_size);
    for (uint32_t y = 0; y < height; ++y) {
        raw_buf.push_back(0); // filter type None
        const uint8_t* src_row = rgba + static_cast<size_t>(y) * row_pitch_bytes;
        raw_buf.insert(raw_buf.end(), src_row, src_row + row_bytes);
    }

    for (uint8_t b : raw_buf) {
        s1 = (s1 + b) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }

    size_t offset = 0;
    while (offset < raw_buf.size()) {
        const size_t chunk = (std::min<size_t>)(65535u, raw_buf.size() - offset);
        const bool is_final = (offset + chunk >= raw_buf.size());
        zlib_data.push_back(is_final ? 0x01u : 0x00u);
        const uint16_t len16 = static_cast<uint16_t>(chunk);
        const uint16_t nlen16 = static_cast<uint16_t>(~len16);
        zlib_data.push_back(static_cast<uint8_t>(len16 & 0xFFu));
        zlib_data.push_back(static_cast<uint8_t>((len16 >> 8) & 0xFFu));
        zlib_data.push_back(static_cast<uint8_t>(nlen16 & 0xFFu));
        zlib_data.push_back(static_cast<uint8_t>((nlen16 >> 8) & 0xFFu));
        zlib_data.insert(zlib_data.end(),
                         raw_buf.data() + offset,
                         raw_buf.data() + offset + chunk);
        offset += chunk;
    }
    append_be32(zlib_data, (s2 << 16) | s1);

    std::vector<uint8_t> png;
    png.reserve(zlib_data.size() + 128u);
    static constexpr uint8_t kSig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    png.insert(png.end(), kSig, kSig + 8);

    uint8_t ihdr[13]{};
    ihdr[0] = static_cast<uint8_t>((width >> 24) & 0xFFu);
    ihdr[1] = static_cast<uint8_t>((width >> 16) & 0xFFu);
    ihdr[2] = static_cast<uint8_t>((width >> 8) & 0xFFu);
    ihdr[3] = static_cast<uint8_t>(width & 0xFFu);
    ihdr[4] = static_cast<uint8_t>((height >> 24) & 0xFFu);
    ihdr[5] = static_cast<uint8_t>((height >> 16) & 0xFFu);
    ihdr[6] = static_cast<uint8_t>((height >> 8) & 0xFFu);
    ihdr[7] = static_cast<uint8_t>(height & 0xFFu);
    ihdr[8] = 8; // bit depth
    ihdr[9] = 6; // color type RGBA
    ihdr[10] = 0;
    ihdr[11] = 0;
    ihdr[12] = 0;
    append_png_chunk(png, "IHDR", ihdr, sizeof(ihdr));
    append_png_chunk(png, "IDAT", zlib_data.data(), zlib_data.size());
    append_png_chunk(png, "IEND", nullptr, 0);

    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;
    ofs.write(reinterpret_cast<const char*>(png.data()),
              static_cast<std::streamsize>(png.size()));
    return ofs.good();
}

Dx12Swapchain& Dx12Swapchain::instance() {
    static Dx12Swapchain inst;
    return inst;
}

bool Dx12Swapchain::initialize(HWND hwnd, uint32_t width, uint32_t height) {
    if (valid_) return true;

    auto& ctx_mgr = Dx12ContextManager::instance();
    if (!ctx_mgr.is_valid()) {
        const auto cfg = mendoza::os::load_runtime_config();
        if (!ctx_mgr.initialize(cfg.vram_budget_mb)) {
            spdlog::error("[Dx12Swapchain] Cannot initialize: Dx12ContextManager invalid");
            return false;
        }
    }
    const Dx12Context& ctx = ctx_mgr.ctx();

    width_ = (std::max<uint32_t>)(width, 320u);
    height_ = (std::max<uint32_t>)(height, 240u);
    allow_tearing_ = ctx.allow_tearing;
    quit_requested_ = false;

    if (!hwnd) {
        if (!SDL_WasInit(SDL_INIT_VIDEO)) {
            if (!SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_GAMEPAD)) {
                spdlog::error("[Dx12Swapchain] SDL_InitSubSystem failed: {}", SDL_GetError());
                return false;
            }
        }
        sdl_window_ = SDL_CreateWindow(
            "Mendoza | GTA VI — DirectX 12",
            static_cast<int>(width_),
            static_cast<int>(height_),
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        if (!sdl_window_) {
            spdlog::error("[Dx12Swapchain] SDL_CreateWindow failed: {}", SDL_GetError());
            return false;
        }
        owns_sdl_ = true;
        // Apply high-contrast Mendoza x GTA VI window/taskbar icon (64x64 RGBA)
        if (SDL_Surface* icon_surf = SDL_CreateSurfaceFrom(
                mendoza::kMendozaIconWidth,
                mendoza::kMendozaIconHeight,
                SDL_PIXELFORMAT_RGBA32,
                const_cast<uint8_t*>(mendoza::kMendozaIconRgba),
                mendoza::kMendozaIconWidth * 4)) {
            SDL_SetWindowIcon(sdl_window_, icon_surf);
            SDL_DestroySurface(icon_surf);
        }
        SDL_ShowWindow(sdl_window_);
        SDL_RaiseWindow(sdl_window_);

        SDL_PropertiesID props = SDL_GetWindowProperties(sdl_window_);
        hwnd_ = static_cast<HWND>(
            SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));

        // Connect InputBridge on the window thread immediately
        mendoza::input::InputBridge::instance().initialize(sdl_window_);
    } else {
        hwnd_ = hwnd;
        owns_sdl_ = false;
    }

    if (!hwnd_) {
        spdlog::error("[Dx12Swapchain] Failed to resolve Win32 HWND from SDL3 window");
        shutdown();
        return false;
    }

    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.Width = width_;
    sc_desc.Height = height_;
    sc_desc.Format = format_;
    sc_desc.Stereo = FALSE;
    sc_desc.SampleDesc.Count = 1;
    sc_desc.SampleDesc.Quality = 0;
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.BufferCount = kBackBufferCount;
    sc_desc.Scaling = DXGI_SCALING_STRETCH;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    sc_desc.Flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    IDXGISwapChain1* sc1 = nullptr;
    HRESULT hr = ctx.factory->CreateSwapChainForHwnd(
        ctx.direct_queue, hwnd_, &sc_desc, nullptr, nullptr, &sc1);
    if (FAILED(hr) || !sc1) {
        spdlog::error("[Dx12Swapchain] CreateSwapChainForHwnd failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown();
        return false;
    }

    ctx.factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    hr = sc1->QueryInterface(IID_PPV_ARGS(&swapchain_));
    sc1->Release();
    if (FAILED(hr) || !swapchain_) {
        spdlog::error("[Dx12Swapchain] QueryInterface(IDXGISwapChain4) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown();
        return false;
    }

    // RTV descriptor heap
    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = kBackBufferCount;
    rtv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    hr = ctx.device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&rtv_heap_));
    if (FAILED(hr) || !rtv_heap_) {
        spdlog::error("[Dx12Swapchain] CreateDescriptorHeap(RTV) failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown();
        return false;
    }
    rtv_heap_->SetName(L"Mendoza_SwapchainRtvHeap");
    rtv_stride_ = ctx.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    if (!create_backbuffer_rtvs()) {
        shutdown();
        return false;
    }

    // Command allocators + command list + fence
    for (uint32_t i = 0; i < kBackBufferCount; ++i) {
        hr = ctx.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                IID_PPV_ARGS(&allocators_[i]));
        if (FAILED(hr) || !allocators_[i]) {
            spdlog::error("[Dx12Swapchain] CreateCommandAllocator[{}] failed: 0x{:08X}",
                          i, static_cast<uint32_t>(hr));
            shutdown();
            return false;
        }
        wchar_t name[64];
        swprintf_s(name, L"Mendoza_PresentAlloc_%u", i);
        allocators_[i]->SetName(name);
        frame_fences_[i] = 0;
    }

    hr = ctx.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                       allocators_[0], nullptr, IID_PPV_ARGS(&cmd_list_));
    if (FAILED(hr) || !cmd_list_) {
        spdlog::error("[Dx12Swapchain] CreateCommandList failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown();
        return false;
    }
    cmd_list_->SetName(L"Mendoza_PresentCmdList");
    cmd_list_->Close();

    hr = ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_));
    if (FAILED(hr) || !fence_) {
        spdlog::error("[Dx12Swapchain] CreateFence failed: 0x{:08X}",
                      static_cast<uint32_t>(hr));
        shutdown();
        return false;
    }
    fence_->SetName(L"Mendoza_SwapchainFence");
    fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!fence_event_) {
        spdlog::error("[Dx12Swapchain] CreateEventW(fence) failed: err={}", GetLastError());
        shutdown();
        return false;
    }
    next_fence_ = 1;

    valid_ = true;
    spdlog::info("[Dx12Swapchain] Initialized IDXGISwapChain4 {}x{} fmt={} buffers={} tearing={}",
                 width_, height_, static_cast<int>(format_), kBackBufferCount,
                 allow_tearing_ ? "YES" : "NO");
    return true;
}

bool Dx12Swapchain::create_backbuffer_rtvs() {
    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();
    D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    for (uint32_t i = 0; i < kBackBufferCount; ++i) {
        HRESULT hr = swapchain_->GetBuffer(i, IID_PPV_ARGS(&backbuffers_[i]));
        if (FAILED(hr) || !backbuffers_[i]) {
            spdlog::error("[Dx12Swapchain] GetBuffer({}) failed: 0x{:08X}",
                          i, static_cast<uint32_t>(hr));
            return false;
        }
        wchar_t name[64];
        swprintf_s(name, L"Mendoza_BackBuffer_%u", i);
        backbuffers_[i]->SetName(name);
        ctx.device->CreateRenderTargetView(backbuffers_[i], nullptr, rtv);
        rtv.ptr += rtv_stride_;
    }
    return true;
}

void Dx12Swapchain::release_backbuffers() {
    for (uint32_t i = 0; i < kBackBufferCount; ++i) {
        safe_release(backbuffers_[i]);
    }
}

uint32_t Dx12Swapchain::current_backbuffer_index() const {
    return swapchain_ ? swapchain_->GetCurrentBackBufferIndex() : 0u;
}

void Dx12Swapchain::wait_all_frames() {
    if (!fence_ || !fence_event_) return;
    if (fence_->GetCompletedValue() == UINT64_MAX) return;
    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.direct_queue) return;
    const uint64_t val = next_fence_++;
    if (SUCCEEDED(ctx.direct_queue->Signal(fence_, val))) {
        const uint64_t completed = fence_->GetCompletedValue();
        if (completed == UINT64_MAX) return;
        if (completed < val) {
            if (SUCCEEDED(fence_->SetEventOnCompletion(val, fence_event_))) {
                const DWORD wr = WaitForSingleObject(fence_event_, 5000);
                const uint64_t post = fence_->GetCompletedValue();
                if (wr != WAIT_OBJECT_0 || post < val) {
                    spdlog::warn("[Dx12Swapchain] wait_all_frames wait={} completed={} target={}",
                                 static_cast<uint32_t>(wr), post, val);
                    if (post == UINT64_MAX && ctx.device) {
                        Dx12ContextManager::instance().dump_dred_report(ctx.device->GetDeviceRemovedReason());
                    }
                }
            }
        }
    }
}

void Dx12Swapchain::resize(uint32_t width, uint32_t height) {
    if (!valid_ || !swapchain_ || width == 0 || height == 0) return;
    if (Dx12ContextManager::instance().device_lost_count() > 0u) {
        valid_ = false;
        return;
    }
    if (width == width_ && height == height_) return;

    wait_all_frames();
    release_backbuffers();

    const UINT flags = allow_tearing_ ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;
    HRESULT hr = swapchain_->ResizeBuffers(kBackBufferCount, width, height, format_, flags);
    if (FAILED(hr)) {
        spdlog::error("[Dx12Swapchain] ResizeBuffers({}x{}) failed: 0x{:08X}",
                      width, height, static_cast<uint32_t>(hr));
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            Dx12ContextManager::instance().dump_dred_report(hr);
        }
        valid_ = false;
        return;
    }

    width_ = width;
    height_ = height;
    if (!create_backbuffer_rtvs()) {
        spdlog::error("[Dx12Swapchain] create_backbuffer_rtvs() failed after resize({}x{})", width_, height_);
        valid_ = false;
        return;
    }
    spdlog::info("[Dx12Swapchain] Resized to {}x{}", width_, height_);
}

bool Dx12Swapchain::ensure_readback_buffer(uint32_t width, uint32_t height) {
    const uint32_t pitch = align_up_u32(width * 4u, D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
    if (readback_buf_ && readback_w_ == width && readback_h_ == height && readback_pitch_ == pitch) {
        return true;
    }
    safe_release(readback_buf_);

    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = static_cast<uint64_t>(pitch) * height;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    HRESULT hr = ctx.device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr, IID_PPV_ARGS(&readback_buf_));
    if (FAILED(hr) || !readback_buf_) {
        spdlog::warn("[Dx12Swapchain] CreateCommittedResource(readback {}x{}) failed: 0x{:08X}",
                     width, height, static_cast<uint32_t>(hr));
        return false;
    }
    readback_buf_->SetName(L"Mendoza_VerifyReadback");
    readback_w_ = width;
    readback_h_ = height;
    readback_pitch_ = pitch;
    return true;
}

void Dx12Swapchain::pump_hwnd_messages_if_owner(HWND hwnd) {
    if (!hwnd) return;
    DWORD owner_tid = GetWindowThreadProcessId(hwnd, nullptr);
    if (owner_tid != GetCurrentThreadId()) return;
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT || msg.message == WM_CLOSE) {
            Dx12Swapchain::instance().request_quit();
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

DWORD Dx12Swapchain::wait_event_pumping_hwnd(HANDLE ev, HWND hwnd, DWORD timeout_ms) {
    if (!ev) return WAIT_FAILED;
    if (!hwnd || GetWindowThreadProcessId(hwnd, nullptr) != GetCurrentThreadId()) {
        return WaitForSingleObject(ev, timeout_ms);
    }
    const uint64_t t0 = GetTickCount64();
    while (true) {
        const uint64_t elapsed = GetTickCount64() - t0;
        if (elapsed >= timeout_ms) {
            pump_hwnd_messages_if_owner(hwnd);
            return (WaitForSingleObject(ev, 0) == WAIT_OBJECT_0) ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
        }
        const DWORD rem = static_cast<DWORD>(timeout_ms - elapsed);
        const DWORD slice = (rem < 16u) ? rem : 16u;
        const DWORD wr = MsgWaitForMultipleObjects(1, &ev, FALSE, slice, QS_ALLINPUT);
        if (wr == WAIT_OBJECT_0) {
            return WAIT_OBJECT_0;
        }
        pump_hwnd_messages_if_owner(hwnd);
        if (WaitForSingleObject(ev, 0) == WAIT_OBJECT_0) {
            return WAIT_OBJECT_0;
        }
    }
}

ID3D12GraphicsCommandList* Dx12Swapchain::begin_frame(uint32_t& out_frame_idx,
                                                      D3D12_CPU_DESCRIPTOR_HANDLE& out_rtv,
                                                      ID3D12Resource*& out_backbuffer) {
    pump_hwnd_messages_if_owner(hwnd_);
    if (!valid_ || !swapchain_) return nullptr;

    const uint32_t idx = swapchain_->GetCurrentBackBufferIndex();
    out_frame_idx = idx;

    // Wait for this backbuffer slot's previous GPU submission
    const uint64_t wait_val = frame_fences_[idx];
    if (wait_val != 0) {
        const uint64_t completed = fence_->GetCompletedValue();
        if (completed == UINT64_MAX) {
            const Dx12Context& ctx = Dx12ContextManager::instance().ctx();
            Dx12ContextManager::instance().dump_dred_report(
                ctx.device ? ctx.device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
            valid_ = false;
            return nullptr;
        }
        if (completed < wait_val) {
            if (SUCCEEDED(fence_->SetEventOnCompletion(wait_val, fence_event_))) {
                const DWORD wr = wait_event_pumping_hwnd(fence_event_, hwnd_, 5000);
                const uint64_t post = fence_->GetCompletedValue();
                if (post == UINT64_MAX) {
                    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();
                    Dx12ContextManager::instance().dump_dred_report(
                        ctx.device ? ctx.device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
                    valid_ = false;
                    return nullptr;
                }
                if (wr != WAIT_OBJECT_0 || post < wait_val) {
                    static uint32_t s_begin_timeout_logs = 0u;
                    if (++s_begin_timeout_logs <= 20u) {
                        spdlog::warn("[Dx12Swapchain] begin_frame slot={} wait={} completed={} target={} — skipping frame to protect in-flight allocator",
                                     idx, static_cast<uint32_t>(wr), post, wait_val);
                    }
                    return nullptr;
                }
            }
        }
    }

    if (FAILED(allocators_[idx]->Reset())) return nullptr;
    if (FAILED(cmd_list_->Reset(allocators_[idx], nullptr))) return nullptr;

    out_backbuffer = backbuffers_[idx];
    out_rtv = rtv_heap_->GetCPUDescriptorHandleForHeapStart();
    out_rtv.ptr += static_cast<SIZE_T>(idx) * rtv_stride_;

    D3D12_RESOURCE_BARRIER to_rt{};
    to_rt.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_rt.Transition.pResource = out_backbuffer;
    to_rt.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    to_rt.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    to_rt.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd_list_->ResourceBarrier(1, &to_rt);

    D3D12_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
    D3D12_RECT sc{0, 0, static_cast<LONG>(width_), static_cast<LONG>(height_)};
    cmd_list_->RSSetViewports(1, &vp);
    cmd_list_->RSSetScissorRects(1, &sc);
    cmd_list_->OMSetRenderTargets(1, &out_rtv, FALSE, nullptr);

    return cmd_list_;
}

bool Dx12Swapchain::finalize_readback_and_write_png(uint64_t frame_num,
                                                    const char* source_tag,
                                                    VerifyCaptureMetrics& m,
                                                    const char* custom_png_path) {
    if (!readback_buf_ || readback_w_ == 0 || readback_h_ == 0) return false;

    void* mapped = nullptr;
    D3D12_RANGE range{0, static_cast<SIZE_T>(readback_pitch_) * readback_h_};
    if (FAILED(readback_buf_->Map(0, &range, &mapped)) || !mapped) {
        return false;
    }

    const auto* pixels = static_cast<const uint8_t*>(mapped);
    m = VerifyCaptureMetrics{};
    m.frame = frame_num;
    m.width = readback_w_;
    m.height = readback_h_;
    m.total_px = static_cast<uint64_t>(readback_w_) * readback_h_;

    // Background sample from top-left pixel
    const uint8_t bg_r = pixels[0];
    const uint8_t bg_g = pixels[1];
    const uint8_t bg_b = pixels[2];

    uint64_t sum_r = 0, sum_g = 0, sum_b = 0;
    uint64_t non_bg = 0;
    uint32_t min_x = readback_w_, min_y = readback_h_, max_x = 0, max_y = 0;
    std::unordered_set<uint32_t> qcolors;
    qcolors.reserve(1024);

    uint64_t h = 14695981039346656037ULL;
    for (uint32_t y = 0; y < readback_h_; ++y) {
        const uint8_t* row = pixels + static_cast<size_t>(y) * readback_pitch_;
        for (uint32_t x = 0; x < readback_w_; ++x) {
            const uint8_t r = row[x * 4u + 0u];
            const uint8_t g = row[x * 4u + 1u];
            const uint8_t b = row[x * 4u + 2u];
            sum_r += r;
            sum_g += g;
            sum_b += b;
            if ((r | g | b) != 0) {
                ++m.nonzero_rgb;
            }
            const int dr = static_cast<int>(r) - static_cast<int>(bg_r);
            const int dg = static_cast<int>(g) - static_cast<int>(bg_g);
            const int db = static_cast<int>(b) - static_cast<int>(bg_b);
            if ((dr * dr + dg * dg + db * db) > 36) {
                ++non_bg;
                if (x < min_x) min_x = x;
                if (y < min_y) min_y = y;
                if (x > max_x) max_x = x;
                if (y > max_y) max_y = y;
            }
            if ((x & 3u) == 0 && (y & 3u) == 0) {
                const uint32_t q = ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
                qcolors.insert(q);
                h ^= static_cast<uint64_t>((r << 16) | (g << 8) | b);
                h *= 1099511628211ULL;
            }
        }
    }

    m.nonzero_pct = m.total_px ? (100.0 * static_cast<double>(m.nonzero_rgb) / static_cast<double>(m.total_px)) : 0.0;
    m.non_bg_pct  = m.total_px ? (100.0 * static_cast<double>(non_bg) / static_cast<double>(m.total_px)) : 0.0;
    m.mean_r      = m.total_px ? (static_cast<double>(sum_r) / static_cast<double>(m.total_px)) : 0.0;
    m.mean_g      = m.total_px ? (static_cast<double>(sum_g) / static_cast<double>(m.total_px)) : 0.0;
    m.mean_b      = m.total_px ? (static_cast<double>(sum_b) / static_cast<double>(m.total_px)) : 0.0;
    m.uniq_qcol   = static_cast<uint32_t>(qcolors.size());
    m.hash        = h;
    if (min_x <= max_x && min_y <= max_y) {
        m.bbox_x0 = min_x;
        m.bbox_y0 = min_y;
        m.bbox_x1 = max_x;
        m.bbox_y1 = max_y;
    }

    std::error_code dir_ec;
    std::filesystem::path full_png;
    if (custom_png_path && custom_png_path[0] != '\0') {
        full_png = std::filesystem::path(custom_png_path);
        if (full_png.has_parent_path()) {
            std::filesystem::create_directories(full_png.parent_path(), dir_ec);
        }
    } else {
        std::filesystem::path log_dir("logs");
        char env_log_dir[MAX_PATH]{};
        if (GetEnvironmentVariableA("MENDOZA_LOG_DIR", env_log_dir, MAX_PATH) > 0 && env_log_dir[0] != '\0') {
            log_dir = std::filesystem::path(env_log_dir);
        }
        std::filesystem::create_directories(log_dir, dir_ec);

        char name_buf[64];
        std::snprintf(name_buf, sizeof(name_buf), "verify_frame_%06llu.png",
                      static_cast<unsigned long long>(frame_num));
        full_png = log_dir / name_buf;
    }
    m.png_path = full_png.string();

    const bool png_ok = write_rgba8_png(m.png_path, pixels, readback_w_, readback_h_, readback_pitch_);

    D3D12_RANGE empty_range{0, 0};
    readback_buf_->Unmap(0, &empty_range);

    if (png_ok) {
        spdlog::info(
            "[PresentX-Verify] frame={} src={}x{} dxgi_fmt={} nonzero_rgb={}/{} ({:.2f}%) non_bg={:.2f}% mean_rgb=({:.1f},{:.1f},{:.1f}) uniq_qcol={} hash=0x{:016X} bbox={},{}-{},{} png={} tag={}",
            m.frame,
            m.width, m.height,
            static_cast<int>(format_),
            m.nonzero_rgb, m.total_px, m.nonzero_pct,
            m.non_bg_pct,
            m.mean_r, m.mean_g, m.mean_b,
            m.uniq_qcol,
            m.hash,
            m.bbox_x0, m.bbox_y0, m.bbox_x1, m.bbox_y1,
            m.png_path,
            source_tag ? source_tag : "present");
    }
    return png_ok;
}

bool Dx12Swapchain::end_frame_and_present(uint32_t frame_idx,
                                          uint32_t sync_interval,
                                          bool capture_verify_png,
                                          uint64_t present_frame_number,
                                          const char* source_tag,
                                          VerifyCaptureMetrics* out_metrics,
                                          const char* custom_png_path) {
    if (!valid_ || !swapchain_ || frame_idx >= kBackBufferCount) return false;

    ID3D12Resource* bb = backbuffers_[frame_idx];
    bool did_readback = false;

    if (capture_verify_png && ensure_readback_buffer(width_, height_)) {
        D3D12_RESOURCE_BARRIER to_src{};
        to_src.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_src.Transition.pResource = bb;
        to_src.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_src.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
        to_src.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list_->ResourceBarrier(1, &to_src);

        D3D12_TEXTURE_COPY_LOCATION src_loc{};
        src_loc.pResource = bb;
        src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        src_loc.SubresourceIndex = 0;

        D3D12_TEXTURE_COPY_LOCATION dst_loc{};
        dst_loc.pResource = readback_buf_;
        dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst_loc.PlacedFootprint.Offset = 0;
        dst_loc.PlacedFootprint.Footprint.Format = format_;
        dst_loc.PlacedFootprint.Footprint.Width = width_;
        dst_loc.PlacedFootprint.Footprint.Height = height_;
        dst_loc.PlacedFootprint.Footprint.Depth = 1;
        dst_loc.PlacedFootprint.Footprint.RowPitch = readback_pitch_;

        cmd_list_->CopyTextureRegion(&dst_loc, 0, 0, 0, &src_loc, nullptr);

        D3D12_RESOURCE_BARRIER to_present{};
        to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_present.Transition.pResource = bb;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_SOURCE;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list_->ResourceBarrier(1, &to_present);
        did_readback = true;
    } else {
        D3D12_RESOURCE_BARRIER to_present{};
        to_present.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        to_present.Transition.pResource = bb;
        to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
        to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
        to_present.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        cmd_list_->ResourceBarrier(1, &to_present);
    }

    HRESULT hr = cmd_list_->Close();
    if (FAILED(hr)) {
        static uint32_t s_close_err_logs = 0u;
        if (++s_close_err_logs <= 3u) {
            spdlog::error("[Dx12Swapchain] CommandList::Close failed: 0x{:08X}",
                          static_cast<uint32_t>(hr));
        }
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET ||
            Dx12ContextManager::instance().device_lost_count() > 0u) {
            const Dx12Context& ctx_err = Dx12ContextManager::instance().ctx();
            Dx12ContextManager::instance().dump_dred_report(
                ctx_err.device ? ctx_err.device->GetDeviceRemovedReason() : hr);
            valid_ = false;
        }
        return false;
    }

    const Dx12Context& ctx = Dx12ContextManager::instance().ctx();
    ID3D12CommandList* lists[1] = { cmd_list_ };
    ctx.direct_queue->ExecuteCommandLists(1, lists);

    mendoza::diagnostics::rdoc::on_present(present_frame_number, 0, 0);

    const UINT present_flags = (sync_interval == 0 && allow_tearing_) ? DXGI_PRESENT_ALLOW_TEARING : 0;
    hr = swapchain_->Present(sync_interval, present_flags);
    if (FAILED(hr)) {
        static uint32_t s_present_err_logs = 0u;
        if (++s_present_err_logs <= 3u) {
            spdlog::error("[Dx12Swapchain] IDXGISwapChain4::Present failed: 0x{:08X}",
                          static_cast<uint32_t>(hr));
        }
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            valid_ = false;
            Dx12ContextManager::instance().dump_dred_report(
                ctx.device ? ctx.device->GetDeviceRemovedReason() : hr);
        }
        return false;
    }

    const uint64_t signal_val = next_fence_++;
    ctx.direct_queue->Signal(fence_, signal_val);
    frame_fences_[frame_idx] = signal_val;

    if (did_readback) {
        uint64_t completed = fence_->GetCompletedValue();
        if (completed == UINT64_MAX) {
            valid_ = false;
            Dx12ContextManager::instance().dump_dred_report(
                ctx.device ? ctx.device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
            return false;
        }
        bool readback_ready = (completed >= signal_val);
        if (!readback_ready) {
            if (SUCCEEDED(fence_->SetEventOnCompletion(signal_val, fence_event_))) {
                const DWORD wr = wait_event_pumping_hwnd(fence_event_, hwnd_, 5000);
                completed = fence_->GetCompletedValue();
                if (completed == UINT64_MAX) {
                    valid_ = false;
                    Dx12ContextManager::instance().dump_dred_report(
                        ctx.device ? ctx.device->GetDeviceRemovedReason() : DXGI_ERROR_DEVICE_REMOVED);
                    return false;
                }
                readback_ready = (wr == WAIT_OBJECT_0 && completed >= signal_val);
            }
        }
        if (!readback_ready) {
            spdlog::warn("[Dx12Swapchain] Readback fence timeout (frame={} completed={} < signal={}) — skipping stale PNG write ({})",
                         present_frame_number, completed, signal_val,
                         custom_png_path ? custom_png_path : source_tag);
        } else {
            VerifyCaptureMetrics metrics{};
            if (finalize_readback_and_write_png(present_frame_number, source_tag, metrics, custom_png_path) && out_metrics) {
                *out_metrics = metrics;
            }
        }
    }

    return true;
}

void Dx12Swapchain::present(uint32_t sync_interval) {
    uint32_t idx = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE rtv{};
    ID3D12Resource* bb = nullptr;
    if (!begin_frame(idx, rtv, bb)) return;
    const float clear_col[4] = {0.043f, 0.055f, 0.078f, 1.0f};
    cmd_list_->ClearRenderTargetView(rtv, clear_col, 0, nullptr);
    end_frame_and_present(idx, sync_interval, false, 0, "idle");
}

void Dx12Swapchain::shutdown() {
    if (valid_) {
        wait_all_frames();
    }
    safe_release(readback_buf_);
    readback_w_ = 0;
    readback_h_ = 0;
    readback_pitch_ = 0;

    if (fence_event_) {
        CloseHandle(fence_event_);
        fence_event_ = nullptr;
    }
    safe_release(fence_);
    safe_release(cmd_list_);
    for (uint32_t i = 0; i < kBackBufferCount; ++i) {
        safe_release(allocators_[i]);
        frame_fences_[i] = 0;
    }
    release_backbuffers();
    safe_release(rtv_heap_);
    safe_release(swapchain_);

    if (owns_sdl_ && sdl_window_) {
        SDL_DestroyWindow(sdl_window_);
    }
    sdl_window_ = nullptr;
    owns_sdl_ = false;
    hwnd_ = nullptr;
    valid_ = false;
}

} // namespace mendoza::gpu

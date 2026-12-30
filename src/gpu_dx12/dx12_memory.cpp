// ============================================================================
//  Mendoza | GTA VI — DX12 Memory Manager Implementation (Fase M2)
// ============================================================================

#include "dx12_memory.h"

#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_pipeline.h"
#include "dx12_resource_tracker.h"
#include "dx12_slot70.h"
#include "../os_vfs/memory_emulation.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <psapi.h>

namespace mendoza::gpu {

uint64_t trim_alias_gpu_buf_cache(uint64_t current_frame, uint64_t max_age_frames, uint64_t target_total_bytes);

namespace {

constexpr uint64_t kDefaultSlabBytes     = 64ULL * 1024ULL * 1024ULL; // 64 MiB
constexpr uint64_t kMaxSlabResourceBytes = 32ULL * 1024ULL * 1024ULL; // >32 MiB uses committed
constexpr uint64_t kMaxDefaultSlabCount  = 4ULL;                      // up to 256 MiB pooled slabs (leaves headroom for RAM-reactive committed eviction)
constexpr uint64_t kBudgetCheckInterval  = 15ULL;                     // check every 15 frames
constexpr uint64_t kLruColdFrameAge      = 120ULL;                    // >120 frames without use
constexpr uint64_t kPrivRamSoftPromoteMb   = 13600ULL;
constexpr uint64_t kPrivRamHardPromoteMb   = 14900ULL;
constexpr uint64_t kPrivRamRtHardPromoteMb = 15150ULL;
constexpr uint64_t kPrivRamSmallBufHardMb  = 15300ULL;
constexpr uint64_t kPrivRamUavBufHardMb    = 15450ULL;

std::atomic<uint64_t> g_vram_cache_ms{0};
std::atomic<uint64_t> g_vram_cache_mb{0};
std::atomic<uint64_t> g_priv_cache_mb{0};

uint64_t align_up(uint64_t value, uint64_t alignment) {
    if (alignment <= 1) return value;
    const uint64_t mask = alignment - 1ULL;
    if ((alignment & mask) == 0) {
        return (value + mask) & ~mask;
    }
    return ((value + alignment - 1ULL) / alignment) * alignment;
}

bool read_env_flag(const char* name, bool default_val) {
    char buf[16]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    if (n == 0 || n >= sizeof(buf)) return default_val;
    return buf[0] == '1' || buf[0] == 't' || buf[0] == 'T' || buf[0] == 'y' || buf[0] == 'Y';
}

bool is_block_compressed(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_BC1_TYPELESS:
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
        case DXGI_FORMAT_BC2_TYPELESS:
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
        case DXGI_FORMAT_BC3_TYPELESS:
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
        case DXGI_FORMAT_BC4_TYPELESS:
        case DXGI_FORMAT_BC4_UNORM:
        case DXGI_FORMAT_BC4_SNORM:
        case DXGI_FORMAT_BC5_TYPELESS:
        case DXGI_FORMAT_BC5_UNORM:
        case DXGI_FORMAT_BC5_SNORM:
        case DXGI_FORMAT_BC6H_TYPELESS:
        case DXGI_FORMAT_BC6H_UF16:
        case DXGI_FORMAT_BC6H_SF16:
        case DXGI_FORMAT_BC7_TYPELESS:
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            return true;
        default:
            return false;
    }
}

bool is_depth_format(DXGI_FORMAT fmt) {
    switch (fmt) {
        case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
        case DXGI_FORMAT_D32_FLOAT:
        case DXGI_FORMAT_D24_UNORM_S8_UINT:
        case DXGI_FORMAT_D16_UNORM:
        case DXGI_FORMAT_R32G8X24_TYPELESS:
        case DXGI_FORMAT_R32_TYPELESS:
        case DXGI_FORMAT_R24G8_TYPELESS:
        case DXGI_FORMAT_R16_TYPELESS:
            return true;
        default:
            return false;
    }
}

bool is_known_pc_dxgi_format(DXGI_FORMAT fmt) {
    const uint32_t u = static_cast<uint32_t>(fmt);
    return u > 0u && u <= static_cast<uint32_t>(DXGI_FORMAT_B4G4R4A4_UNORM);
}

} // namespace

bool sanitize_dx12_resource_desc(const D3D12_RESOURCE_DESC& guest_desc,
                                 D3D12_RESOURCE_DESC& out_native_desc) {
    out_native_desc = guest_desc;
    out_native_desc.Alignment = 0; // Let D3D12 choose valid PC alignment

    if (out_native_desc.Dimension == D3D12_RESOURCE_DIMENSION_UNKNOWN ||
        out_native_desc.Dimension > D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        return false;
    }

    if (out_native_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        if (out_native_desc.Width == 0) out_native_desc.Width = 256ULL;
        out_native_desc.Width = align_up(out_native_desc.Width, 256ULL);
        out_native_desc.Height = 1;
        out_native_desc.DepthOrArraySize = 1;
        out_native_desc.MipLevels = 1;
        out_native_desc.Format = DXGI_FORMAT_UNKNOWN;
        out_native_desc.SampleDesc.Count = 1;
        out_native_desc.SampleDesc.Quality = 0;
        out_native_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        out_native_desc.Flags &= (D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
                                  D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
        return true;
    }

    // Texture 1D / 2D / 3D
    if (out_native_desc.Width == 0 || out_native_desc.Height == 0) return false;
    if (out_native_desc.Width > 16384ULL || out_native_desc.Height > 16384u) return false;
    if (out_native_desc.DepthOrArraySize == 0) out_native_desc.DepthOrArraySize = 1;
    if (out_native_desc.MipLevels == 0) out_native_desc.MipLevels = 1;
    if (out_native_desc.SampleDesc.Count == 0) {
        out_native_desc.SampleDesc.Count = 1;
        out_native_desc.SampleDesc.Quality = 0;
    }
    if (out_native_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE1D) {
        out_native_desc.Height = 1;
        out_native_desc.SampleDesc = {1, 0};
    } else if (out_native_desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D) {
        out_native_desc.SampleDesc = {1, 0};
    }

    // Strip Scarlett-specific texture layout codes (>= 0x100, e.g. SW_4KB_S)
    if (static_cast<uint32_t>(out_native_desc.Layout) >= 0x100u ||
        out_native_desc.Layout == D3D12_TEXTURE_LAYOUT_ROW_MAJOR) {
        out_native_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    }

    if (!is_known_pc_dxgi_format(out_native_desc.Format)) {
        out_native_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    }

    // Clamp mip levels to valid maximum for the dimensions
    const uint64_t max_dim = (std::max<uint64_t>)(
        out_native_desc.Width,
        static_cast<uint64_t>(out_native_desc.Height));
    UINT16 max_mips = 1;
    for (uint64_t d = max_dim; d > 1; d >>= 1) ++max_mips;
    if (out_native_desc.MipLevels > max_mips) {
        out_native_desc.MipLevels = max_mips;
    }

    // Strip incompatible flags to keep Debug Layer + GBV clean
    if (is_block_compressed(out_native_desc.Format)) {
        // BCn dimensions must be multiples of 4 on DX12
        out_native_desc.Width = align_up(out_native_desc.Width, 4ULL);
        out_native_desc.Height = static_cast<UINT>(align_up(out_native_desc.Height, 4ULL));
        out_native_desc.Flags &= ~(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                   D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
                                   D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    }
    switch (out_native_desc.Format) {
        case DXGI_FORMAT_B4G4R4A4_UNORM:
        case DXGI_FORMAT_R9G9B9E5_SHAREDEXP:
        case DXGI_FORMAT_R8G8_B8G8_UNORM:
        case DXGI_FORMAT_G8R8_G8B8_UNORM:
        case DXGI_FORMAT_R1_UNORM:
        case DXGI_FORMAT_R10G10B10_XR_BIAS_A2_UNORM:
        case DXGI_FORMAT_B8G8R8X8_TYPELESS:
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
        case DXGI_FORMAT_NV12:
        case DXGI_FORMAT_420_OPAQUE:
        case DXGI_FORMAT_YUY2:
            out_native_desc.Flags &= ~(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            break;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        case DXGI_FORMAT_B5G6R5_UNORM:
        case DXGI_FORMAT_B5G5R5A1_UNORM:
        case DXGI_FORMAT_A8_UNORM:
            out_native_desc.Flags &= ~D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            break;
        default:
            break;
    }
    if (out_native_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) {
        if (!is_depth_format(out_native_desc.Format)) {
            out_native_desc.Flags &= ~D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        } else {
            out_native_desc.Flags &= ~(D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        }
    }
    if (out_native_desc.SampleDesc.Count > 1) {
        out_native_desc.MipLevels = 1;
        out_native_desc.Flags &= ~D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    }

    // Allow aliasing UNORM <-> SRGB views on 8-bit RTs and SRGB-capable SRV textures
    // (Xbox Scarlett routinely binds UNORM_SRGB views on UNORM resources and vice versa).
    switch (out_native_desc.Format) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            out_native_desc.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
            break;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            out_native_desc.Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
            break;
        case DXGI_FORMAT_BC1_UNORM:
        case DXGI_FORMAT_BC1_UNORM_SRGB:
            out_native_desc.Format = DXGI_FORMAT_BC1_TYPELESS;
            break;
        case DXGI_FORMAT_BC2_UNORM:
        case DXGI_FORMAT_BC2_UNORM_SRGB:
            out_native_desc.Format = DXGI_FORMAT_BC2_TYPELESS;
            break;
        case DXGI_FORMAT_BC3_UNORM:
        case DXGI_FORMAT_BC3_UNORM_SRGB:
            out_native_desc.Format = DXGI_FORMAT_BC3_TYPELESS;
            break;
        case DXGI_FORMAT_BC7_UNORM:
        case DXGI_FORMAT_BC7_UNORM_SRGB:
            out_native_desc.Format = DXGI_FORMAT_BC7_TYPELESS;
            break;
        default:
            break;
    }

    // Strip Xbox-only high flag bits
    constexpr UINT kAllowedPcFlags =
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
        D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL |
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
        D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;
    out_native_desc.Flags = static_cast<D3D12_RESOURCE_FLAGS>(
        static_cast<UINT>(out_native_desc.Flags) & kAllowedPcFlags);

    return true;
}

Dx12MemoryManager& Dx12MemoryManager::instance() {
    static Dx12MemoryManager inst;
    return inst;
}

bool Dx12MemoryManager::initialize(uint64_t vram_budget_mb, uint64_t upload_ring_bytes) {
    std::lock_guard lk(mtx_);
    if (initialized_.load(std::memory_order_acquire)) return true;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) {
        spdlog::error("[Dx12Memory] Cannot initialize without a valid Dx12Context");
        return false;
    }

    vram_budget_mb_ = (vram_budget_mb > 0) ? vram_budget_mb : 7054ULL;
    upload_ring_size_ = (std::max<uint64_t>)(align_up(upload_ring_bytes, 65536ULL),
                                             8ULL * 1024ULL * 1024ULL);

    // M1-M2 safety policy: zero-copy section is strictly opt-in (default 0) and
    // OpenExistingHeapFromAddress on VirtualAlloc2 placeholders is forbidden.
    zero_copy_section_opt_in_ = read_env_flag("MENDOZA_DX12_ZERO_COPY_SECTION", false);
    if (zero_copy_section_opt_in_) {
        spdlog::warn("[Dx12Memory] MENDOZA_DX12_ZERO_COPY_SECTION=1 requested; "
                     "Upload Ring remains primary path in M2 (placeholders never imported)");
    }

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = upload_ring_size_;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc = {1, 0};
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    HRESULT hr = ctx.device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
        IID_PPV_ARGS(&upload_ring_));
    if (FAILED(hr) || !upload_ring_) {
        spdlog::error("[Dx12Memory] CreateCommittedResource(UploadRing {} MB) failed: 0x{:08X}",
                      upload_ring_size_ / (1024ULL * 1024ULL), static_cast<uint32_t>(hr));
        return false;
    }
    upload_ring_->SetName(L"Mendoza_UploadRing_L1");
    upload_gpu_va_base_ = upload_ring_->GetGPUVirtualAddress();

    // Persistent map with empty read range (CPU write-only on UPLOAD heap)
    D3D12_RANGE read_range{0, 0};
    void* mapped = nullptr;
    hr = upload_ring_->Map(0, &read_range, &mapped);
    if (FAILED(hr) || !mapped) {
        spdlog::error("[Dx12Memory] UploadRing::Map failed: 0x{:08X}", static_cast<uint32_t>(hr));
        upload_ring_->Release();
        upload_ring_ = nullptr;
        return false;
    }
    upload_mapped_ = static_cast<uint8_t*>(mapped);
    ring_head_ = 0;
    ring_tail_ = 0;
    ring_dirty_ = false;
    upload_unflushed_bytes_.store(0, std::memory_order_relaxed);

    hr = ctx.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&upload_fence_));
    if (FAILED(hr) || !upload_fence_) {
        spdlog::error("[Dx12Memory] CreateFence(UploadRing) failed: 0x{:08X}", static_cast<uint32_t>(hr));
        upload_ring_->Unmap(0, nullptr);
        upload_ring_->Release();
        upload_ring_ = nullptr;
        upload_mapped_ = nullptr;
        return false;
    }
    upload_fence_->SetName(L"Mendoza_UploadRing_Fence");
    upload_fence_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    next_fence_value_ = 1;
    last_timed_out_fence_ = 0;

    initialized_.store(true, std::memory_order_release);
    spdlog::info("[Dx12Memory] Initialized (upload_ring={} MB, vram_budget={} MB, lru_threshold=85% [{} MB], zero_copy_section={})",
                 upload_ring_size_ / (1024ULL * 1024ULL),
                 vram_budget_mb_,
                 (vram_budget_mb_ * 85ULL) / 100ULL,
                 zero_copy_section_opt_in_ ? 1 : 0);
    return true;
}

void Dx12MemoryManager::shutdown() {
    if (!initialized_.exchange(false, std::memory_order_acq_rel)) return;

    Dx12ContextManager::instance().wait_for_gpu_idle();

    std::lock_guard lk(mtx_);
    if (overflow_chunk_) {
        if (overflow_chunk_mapped_) {
            overflow_chunk_->Unmap(0, nullptr);
            overflow_chunk_mapped_ = nullptr;
        }
        overflow_chunk_->Release();
        overflow_chunk_ = nullptr;
        overflow_chunk_gpu_va_ = 0;
        overflow_chunk_size_ = 0;
        overflow_chunk_cursor_ = 0;
    }
    for (auto& ov : deferred_overflows_) {
        if (ov.resource) ov.resource->Release();
    }
    deferred_overflows_.clear();
    in_flight_spans_.clear();
    last_timed_out_fence_ = 0;
    upload_unflushed_bytes_.store(0, std::memory_order_relaxed);

    {
        std::lock_guard slk(slab_mtx_);
        for (auto& slab : default_slabs_) {
            if (slab.heap) slab.heap->Release();
        }
        default_slabs_.clear();
    }

    if (upload_ring_) {
        if (upload_mapped_) {
            upload_ring_->Unmap(0, nullptr);
            upload_mapped_ = nullptr;
        }
        upload_ring_->Release();
        upload_ring_ = nullptr;
    }
    if (upload_fence_) {
        upload_fence_->Release();
        upload_fence_ = nullptr;
    }
    if (upload_fence_event_) {
        CloseHandle(upload_fence_event_);
        upload_fence_event_ = nullptr;
    }
    ring_head_ = 0;
    ring_tail_ = 0;
    ring_dirty_ = false;

    spdlog::info("[Dx12Memory] Shutdown complete (upload_allocs={}, upload_MB={:.1f}, overflows={}, wraps={}, idle_resets={}, promoted={}, evictions={}) {}",
                 upload_alloc_count_.load(std::memory_order_relaxed),
                 static_cast<double>(upload_bytes_total_.load(std::memory_order_relaxed)) / (1024.0 * 1024.0),
                 upload_overflow_count_.load(std::memory_order_relaxed),
                 upload_wrap_count_.load(std::memory_order_relaxed),
                 upload_idle_reset_count_.load(std::memory_order_relaxed),
                 promoted_resource_count_.load(std::memory_order_relaxed),
                 evicted_resources_.load(std::memory_order_relaxed),
                 format_promotion_telemetry(get_promotion_telemetry()));
}

bool Dx12MemoryManager::recycle_completed_locked(uint64_t completed_fence) {
    if (completed_fence == UINT64_MAX) return false;
    if (last_timed_out_fence_ != 0 && completed_fence >= last_timed_out_fence_) {
        last_timed_out_fence_ = 0;
    }
    while (!in_flight_spans_.empty() && in_flight_spans_.front().fence_value <= completed_fence) {
        ring_tail_ = in_flight_spans_.front().end_offset;
        in_flight_spans_.pop_front();
    }
    while (!deferred_overflows_.empty() && deferred_overflows_.front().fence_value <= completed_fence) {
        if (deferred_overflows_.front().resource) {
            deferred_overflows_.front().resource->Release();
        }
        deferred_overflows_.pop_front();
    }
    bool head_reset = false;
    if (in_flight_spans_.empty() && !ring_dirty_) {
        if (ring_head_ != 0) {
            upload_idle_reset_count_.fetch_add(1, std::memory_order_relaxed);
            upload_ring_epoch_.fetch_add(1, std::memory_order_relaxed);
            head_reset = true;
        }
        ring_head_ = 0;
        ring_tail_ = 0;
    }
    return head_reset;
}

bool Dx12MemoryManager::wait_for_fence_value(uint64_t target_value, uint32_t timeout_ms) {
    if (!upload_fence_) return true;
    if (upload_fence_->GetCompletedValue() >= target_value) return true;
    if (upload_fence_event_) {
        if (SUCCEEDED(upload_fence_->SetEventOnCompletion(target_value, upload_fence_event_))) {
            return WaitForSingleObject(upload_fence_event_, timeout_ms) == WAIT_OBJECT_0;
        }
    }
    return false;
}

void Dx12MemoryManager::begin_frame(uint64_t frame_id) {
    if (!initialized_.load(std::memory_order_acquire)) return;
    bool head_reset = false;
    {
        std::lock_guard lk(mtx_);
        if (upload_fence_) {
            head_reset = recycle_completed_locked(upload_fence_->GetCompletedValue());
        }
    }
    if (head_reset) {
        dx12_slot70_on_upload_ring_wrap();
    }
    const uint64_t check_interval =
        (g_priv_cache_mb.load(std::memory_order_relaxed) >= kPrivRamSoftPromoteMb) ? 3ULL : kBudgetCheckInterval;
    if (frame_id == 1 || frame_id >= last_budget_check_frame_ + check_interval) {
        check_vram_budget_and_evict(frame_id);
    }
}

Dx12UploadSlice Dx12MemoryManager::alloc_from_overflow_chunk_locked(uint64_t req_size, uint64_t req_align) {
    Dx12UploadSlice out{};
    if (req_size > kOverflowChunkBytes) {
        ID3D12Resource* ov = create_staging_buffer(
            req_size, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (!ov) return out;
        D3D12_RANGE rr{0, 0};
        void* ptr = nullptr;
        if (FAILED(ov->Map(0, &rr, &ptr)) || !ptr) {
            ov->Release();
            return out;
        }
        deferred_overflows_.push_back({ov, next_fence_value_});
        upload_overflow_count_.fetch_add(1, std::memory_order_relaxed);
        upload_alloc_count_.fetch_add(1, std::memory_order_relaxed);
        upload_bytes_total_.fetch_add(req_size, std::memory_order_relaxed);

        out.resource = ov;
        out.offset = 0;
        out.gpu_va = ov->GetGPUVirtualAddress();
        out.cpu_ptr = ptr;
        out.size = static_cast<size_t>(req_size);
        out.is_overflow = true;
        return out;
    }

    if (overflow_chunk_ && overflow_chunk_mapped_) {
        const uint64_t aligned = align_up(overflow_chunk_cursor_, req_align);
        if (aligned + req_size <= overflow_chunk_size_) {
            overflow_chunk_cursor_ = aligned + req_size;
            upload_alloc_count_.fetch_add(1, std::memory_order_relaxed);
            upload_bytes_total_.fetch_add(req_size, std::memory_order_relaxed);

            out.resource = overflow_chunk_;
            out.offset = aligned;
            out.gpu_va = overflow_chunk_gpu_va_ + aligned;
            out.cpu_ptr = overflow_chunk_mapped_ + aligned;
            out.size = static_cast<size_t>(req_size);
            out.is_overflow = true;
            return out;
        }
        // Current chunk full: retire it to fence-tracked deferred release and allocate a fresh 8 MiB chunk
        overflow_chunk_->Unmap(0, nullptr);
        deferred_overflows_.push_back({overflow_chunk_, next_fence_value_});
        overflow_chunk_ = nullptr;
        overflow_chunk_mapped_ = nullptr;
        overflow_chunk_gpu_va_ = 0;
        overflow_chunk_size_ = 0;
        overflow_chunk_cursor_ = 0;
    }

    ID3D12Resource* chunk = create_staging_buffer(
        kOverflowChunkBytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    if (!chunk) return out;
    D3D12_RANGE rr{0, 0};
    void* ptr = nullptr;
    if (FAILED(chunk->Map(0, &rr, &ptr)) || !ptr) {
        chunk->Release();
        return out;
    }
    overflow_chunk_ = chunk;
    overflow_chunk_mapped_ = static_cast<uint8_t*>(ptr);
    overflow_chunk_gpu_va_ = chunk->GetGPUVirtualAddress();
    overflow_chunk_size_ = kOverflowChunkBytes;
    overflow_chunk_cursor_ = req_size;

    upload_overflow_count_.fetch_add(1, std::memory_order_relaxed);
    upload_alloc_count_.fetch_add(1, std::memory_order_relaxed);
    upload_bytes_total_.fetch_add(req_size, std::memory_order_relaxed);

    out.resource = overflow_chunk_;
    out.offset = 0;
    out.gpu_va = overflow_chunk_gpu_va_;
    out.cpu_ptr = overflow_chunk_mapped_;
    out.size = static_cast<size_t>(req_size);
    out.is_overflow = true;
    return out;
}

Dx12UploadSlice Dx12MemoryManager::allocate_upload(size_t size_bytes, size_t alignment) {
    Dx12UploadSlice out{};
    if (!initialized_.load(std::memory_order_acquire) || size_bytes == 0) return out;

    const uint64_t req_align = (std::max<uint64_t>)(alignment, 256ULL);
    const uint64_t req_size = align_up(static_cast<uint64_t>(size_bytes), 256ULL);

    bool did_wrap = false;
    {
        std::lock_guard lk(mtx_);
        if (!upload_ring_ || !upload_mapped_) return out;

        bool break_for_large = false;
        // Large allocations (> half ring) go to a dedicated fence-tracked overflow buffer
        if (req_size > upload_ring_size_ / 2ULL) {
            if (upload_fence_) {
                did_wrap = recycle_completed_locked(upload_fence_->GetCompletedValue()) || did_wrap;
            }
            out = alloc_from_overflow_chunk_locked(req_size, req_align);
            break_for_large = true;
        }

        if (!break_for_large) {
            auto try_fit = [&](uint64_t& out_offset) -> bool {
                if (ring_head_ >= ring_tail_) {
                    const uint64_t aligned = align_up(ring_head_, req_align);
                    if (aligned + req_size <= upload_ring_size_) {
                        out_offset = aligned;
                        ring_head_ = aligned + req_size;
                        return true;
                    }
                    // Wrap around to offset 0 if space exists before ring_tail_
                    if (req_size < ring_tail_) {
                        out_offset = 0;
                        ring_head_ = req_size;
                        upload_wrap_count_.fetch_add(1, std::memory_order_relaxed);
                        upload_ring_epoch_.fetch_add(1, std::memory_order_relaxed);
                        did_wrap = true;
                        return true;
                    }
                    return false;
                } else {
                    const uint64_t aligned = align_up(ring_head_, req_align);
                    if (aligned + req_size < ring_tail_) {
                        out_offset = aligned;
                        ring_head_ = aligned + req_size;
                        return true;
                    }
                    return false;
                }
            };

            uint64_t off = 0;
            bool fitted = try_fit(off);
            if (!fitted && upload_fence_) {
                did_wrap = recycle_completed_locked(upload_fence_->GetCompletedValue()) || did_wrap;
                fitted = try_fit(off);
            }
            if (!fitted && !in_flight_spans_.empty()) {
                // Wait briefly for the oldest in-flight span; if the same fence already timed out,
                // fall through immediately to the 8 MiB overflow chunk pool without cascading 50 ms stalls.
                const uint64_t wait_val = in_flight_spans_.front().fence_value;
                if (wait_val != last_timed_out_fence_) {
                    upload_fence_stalls_.fetch_add(1, std::memory_order_relaxed);
                    if (!wait_for_fence_value(wait_val, 150)) {
                        last_timed_out_fence_ = wait_val;
                    } else {
                        last_timed_out_fence_ = 0;
                    }
                    if (upload_fence_) {
                        did_wrap = recycle_completed_locked(upload_fence_->GetCompletedValue()) || did_wrap;
                    }
                    fitted = try_fit(off);
                }
            }

            if (fitted) {
                ring_dirty_ = true;
                upload_alloc_count_.fetch_add(1, std::memory_order_relaxed);
                upload_bytes_total_.fetch_add(req_size, std::memory_order_relaxed);
                upload_unflushed_bytes_.fetch_add(req_size, std::memory_order_relaxed);

                out.resource = upload_ring_;
                out.offset = off;
                out.gpu_va = upload_gpu_va_base_ + off;
                out.cpu_ptr = upload_mapped_ + off;
                out.size = static_cast<size_t>(req_size);
                out.is_overflow = false;
            } else {
                // Ring still full (single frame exceeded 128 MiB ring): sub-allocate from 8 MiB overflow chunks
                out = alloc_from_overflow_chunk_locked(req_size, req_align);
            }
        }
    }
    if (did_wrap) {
        dx12_slot70_on_upload_ring_wrap();
    }
    return out;
}

Dx12UploadSlice Dx12MemoryManager::try_allocate_upload_no_overflow(size_t size_bytes, size_t alignment) {
    Dx12UploadSlice out{};
    if (!initialized_.load(std::memory_order_acquire) || size_bytes == 0) return out;

    const uint64_t req_align = (std::max<uint64_t>)(alignment, 256ULL);
    const uint64_t req_size = align_up(static_cast<uint64_t>(size_bytes), 256ULL);

    bool did_wrap = false;
    {
        std::lock_guard lk(mtx_);
        if (!upload_ring_ || !upload_mapped_) return out;
        if (req_size > upload_ring_size_ / 2ULL) return out;

        auto try_fit = [&](uint64_t& out_offset) -> bool {
            if (ring_head_ >= ring_tail_) {
                const uint64_t aligned = align_up(ring_head_, req_align);
                if (aligned + req_size <= upload_ring_size_) {
                    out_offset = aligned;
                    ring_head_ = aligned + req_size;
                    return true;
                }
                if (req_size < ring_tail_) {
                    out_offset = 0;
                    ring_head_ = req_size;
                    upload_wrap_count_.fetch_add(1, std::memory_order_relaxed);
                    upload_ring_epoch_.fetch_add(1, std::memory_order_relaxed);
                    did_wrap = true;
                    return true;
                }
                return false;
            } else {
                const uint64_t aligned = align_up(ring_head_, req_align);
                if (aligned + req_size < ring_tail_) {
                    out_offset = aligned;
                    ring_head_ = aligned + req_size;
                    return true;
                }
                return false;
            }
        };

        uint64_t off = 0;
        bool fitted = try_fit(off);
        if (!fitted && upload_fence_) {
            did_wrap = recycle_completed_locked(upload_fence_->GetCompletedValue()) || did_wrap;
            fitted = try_fit(off);
        }
        if (fitted) {
            ring_dirty_ = true;
            upload_alloc_count_.fetch_add(1, std::memory_order_relaxed);
            upload_bytes_total_.fetch_add(req_size, std::memory_order_relaxed);
            upload_unflushed_bytes_.fetch_add(req_size, std::memory_order_relaxed);

            out.resource = upload_ring_;
            out.offset = off;
            out.gpu_va = upload_gpu_va_base_ + off;
            out.cpu_ptr = upload_mapped_ + off;
            out.size = static_cast<size_t>(req_size);
            out.is_overflow = false;
        }
    }
    if (did_wrap) {
        dx12_slot70_on_upload_ring_wrap();
    }
    return out;
}

uint64_t Dx12MemoryManager::signal_upload_fence(ID3D12CommandQueue* queue) {
    if (!initialized_.load(std::memory_order_acquire)) return 0;

    std::lock_guard lk(mtx_);
    if (!upload_fence_) return 0;

    ID3D12CommandQueue* target_q = queue;
    if (!target_q) {
        const auto& ctx = Dx12ContextManager::instance().ctx();
        target_q = ctx.direct_queue;
    }
    if (!target_q) return 0;

    if (!ring_dirty_ && deferred_overflows_.empty() && !overflow_chunk_) {
        return next_fence_value_ - 1ULL;
    }

    const uint64_t fv = next_fence_value_++;
    if (SUCCEEDED(target_q->Signal(upload_fence_, fv))) {
        if (ring_dirty_) {
            in_flight_spans_.push_back({ring_head_, fv});
            ring_dirty_ = false;
        }
        upload_unflushed_bytes_.store(0, std::memory_order_relaxed);
        if (overflow_chunk_) {
            if (overflow_chunk_mapped_) {
                overflow_chunk_->Unmap(0, nullptr);
                overflow_chunk_mapped_ = nullptr;
            }
            deferred_overflows_.push_back({overflow_chunk_, fv});
            overflow_chunk_ = nullptr;
            overflow_chunk_gpu_va_ = 0;
            overflow_chunk_size_ = 0;
            overflow_chunk_cursor_ = 0;
        }
        return fv;
    }
    return 0;
}

void Dx12MemoryManager::recycle_completed_uploads() {
    if (!initialized_.load(std::memory_order_acquire)) return;
    bool head_reset = false;
    {
        std::lock_guard lk(mtx_);
        if (upload_fence_) {
            head_reset = recycle_completed_locked(upload_fence_->GetCompletedValue());
        }
    }
    if (head_reset) {
        dx12_slot70_on_upload_ring_wrap();
    }
}

void Dx12MemoryManager::flush_uploads_sync() {
    if (!initialized_.load(std::memory_order_acquire)) return;
    uint64_t target = 0;
    {
        std::lock_guard lk(mtx_);
        if (!upload_fence_) return;
        if (ring_dirty_ || overflow_chunk_) {
            const auto& ctx = Dx12ContextManager::instance().ctx();
            if (ctx.direct_queue) {
                const uint64_t fv = next_fence_value_++;
                if (SUCCEEDED(ctx.direct_queue->Signal(upload_fence_, fv))) {
                    if (ring_dirty_) {
                        in_flight_spans_.push_back({ring_head_, fv});
                        ring_dirty_ = false;
                    }
                    upload_unflushed_bytes_.store(0, std::memory_order_relaxed);
                    if (overflow_chunk_) {
                        if (overflow_chunk_mapped_) {
                            overflow_chunk_->Unmap(0, nullptr);
                            overflow_chunk_mapped_ = nullptr;
                        }
                        deferred_overflows_.push_back({overflow_chunk_, fv});
                        overflow_chunk_ = nullptr;
                        overflow_chunk_gpu_va_ = 0;
                        overflow_chunk_size_ = 0;
                        overflow_chunk_cursor_ = 0;
                    }
                }
            }
        }
        target = next_fence_value_ - 1ULL;
    }
    if (target > 0) {
        wait_for_fence_value(target, 1000);
        bool head_reset = false;
        {
            std::lock_guard lk(mtx_);
            if (upload_fence_) {
                head_reset = recycle_completed_locked(upload_fence_->GetCompletedValue());
            }
        }
        if (head_reset) {
            dx12_slot70_on_upload_ring_wrap();
        }
    }
}

ID3D12Resource* Dx12MemoryManager::try_alloc_from_default_slab_locked(
    ID3D12Device10* dev,
    const D3D12_RESOURCE_DESC& native_desc,
    D3D12_RESOURCE_STATES initial_state,
    uint64_t alloc_size,
    uint64_t alloc_align,
    bool allow_new_slab) {
    if (alloc_size == 0 || alloc_size > kMaxSlabResourceBytes) return nullptr;

    const D3D12_HEAP_FLAGS req_flags = D3D12_HEAP_FLAG_NONE;
    for (auto& slab : default_slabs_) {
        if (slab.flags != req_flags || !slab.heap) continue;
        const uint64_t off = align_up(slab.cursor, alloc_align);
        if (off + alloc_size <= slab.size_bytes) {
            ID3D12Resource* res = nullptr;
            const HRESULT hr = dev->CreatePlacedResource(
                slab.heap, off, &native_desc, initial_state, nullptr, IID_PPV_ARGS(&res));
            if (SUCCEEDED(hr) && res) {
                slab.cursor = off + alloc_size;
                return res;
            }
        }
    }

    if (!allow_new_slab || default_slabs_.size() >= kMaxDefaultSlabCount) return nullptr;

    D3D12_HEAP_DESC hd{};
    hd.SizeInBytes = kDefaultSlabBytes;
    hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
    hd.Properties.CreationNodeMask = 1;
    hd.Properties.VisibleNodeMask = 1;
    hd.Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    hd.Flags = req_flags;

    ID3D12Heap* heap = nullptr;
    const HRESULT hr = dev->CreateHeap(&hd, IID_PPV_ARGS(&heap));
    if (FAILED(hr) || !heap) return nullptr;
    heap->SetName(L"Mendoza_DefaultVRAM_Slab64M");

    DefaultHeapSlab slab{};
    slab.heap = heap;
    slab.size_bytes = kDefaultSlabBytes;
    slab.cursor = 0;
    slab.flags = req_flags;

    const uint64_t off = align_up(slab.cursor, alloc_align);
    ID3D12Resource* res = nullptr;
    if (off + alloc_size <= slab.size_bytes &&
        SUCCEEDED(dev->CreatePlacedResource(
            slab.heap, off, &native_desc, initial_state, nullptr, IID_PPV_ARGS(&res))) &&
        res) {
        slab.cursor = off + alloc_size;
        default_slabs_.push_back(slab);
        return res;
    }

    heap->Release();
    return nullptr;
}

ID3D12Resource* Dx12MemoryManager::create_default_resource(
    const D3D12_RESOURCE_DESC& guest_desc,
    D3D12_RESOURCE_STATES initial_state,
    uint64_t* out_allocated_bytes) {
    if (out_allocated_bytes) *out_allocated_bytes = 0;
    if (!initialized_.load(std::memory_order_acquire)) return nullptr;

    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device) return nullptr;

    D3D12_RESOURCE_DESC native_desc{};
    if (!sanitize_dx12_resource_desc(guest_desc, native_desc)) {
        return nullptr;
    }

    const D3D12_RESOURCE_ALLOCATION_INFO info =
        ctx.device->GetResourceAllocationInfo(0, 1, &native_desc);
    if (info.SizeInBytes == 0 || info.SizeInBytes == UINT64_MAX) {
        return nullptr;
    }

    // Respect both VRAM budget and Private RAM commit budget (WDDM mirrors DEFAULT VRAM in PrivateUsage).
    // Cached 100 ms TTL so hot promotions avoid per-resource syscalls even under PrivRAM pressure.
    const uint64_t now_ms = GetTickCount64();
    const uint64_t req_mb = (info.SizeInBytes + (1024ULL * 1024ULL - 1ULL)) / (1024ULL * 1024ULL);
    const auto note_priv_peak = [this](uint64_t mb) {
        uint64_t cur = priv_peak_seen_mb_.load(std::memory_order_relaxed);
        while (mb > cur &&
               !priv_peak_seen_mb_.compare_exchange_weak(cur, mb, std::memory_order_relaxed, std::memory_order_relaxed)) {
        }
    };
    uint64_t cur_vram_mb = g_vram_cache_mb.load(std::memory_order_relaxed);
    uint64_t cur_priv_mb = g_priv_cache_mb.load(std::memory_order_relaxed);
    uint64_t last_ms = g_vram_cache_ms.load(std::memory_order_relaxed);
    if (last_ms == 0 || (now_ms - last_ms) >= 100ULL) {
        cur_vram_mb = Dx12ContextManager::instance().query_vram_usage_mb();
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            cur_priv_mb = static_cast<uint64_t>(pmc.PrivateUsage / (1024ULL * 1024ULL));
        }
        g_vram_cache_mb.store(cur_vram_mb, std::memory_order_relaxed);
        g_priv_cache_mb.store(cur_priv_mb, std::memory_order_relaxed);
        g_vram_cache_ms.store(now_ms, std::memory_order_relaxed);
        last_ms = now_ms;
    }
    note_priv_peak(cur_priv_mb);

    ID3D12Resource* res = nullptr;
    const uint64_t align = (info.Alignment >= 65536ULL) ? info.Alignment : 65536ULL;
    const bool is_rt_or_ds =
        (native_desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                              D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL)) != 0;
    const bool eligible_for_slab =
        (native_desc.SampleDesc.Count == 1) &&
        (info.SizeInBytes <= kMaxSlabResourceBytes) &&
        !is_rt_or_ds;

    const bool over_vram = (cur_vram_mb + req_mb > vram_budget_mb_);
    const bool over_priv = (cur_priv_mb + req_mb > kPrivRamHardPromoteMb);
    if (over_vram || over_priv) {
        // Reutilizar espacio libre en slabs DEFAULT ya reservados no consume VRAM ni PrivRAM extra.
        if (eligible_for_slab) {
            std::lock_guard slk(slab_mtx_);
            res = try_alloc_from_default_slab_locked(
                ctx.device, native_desc, initial_state, info.SizeInBytes, align, /*allow_new_slab=*/false);
            if (res) {
                static std::atomic<uint32_t> s_slab_reuse_logs{0};
                if (s_slab_reuse_logs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
                    spdlog::info("[Dx12Memory] Reused existing slab ({} MB, dim={}) under pressure (VRAM={} MB, PrivRAM={} MB)",
                                 req_mb, static_cast<uint32_t>(native_desc.Dimension), cur_vram_mb, cur_priv_mb);
                }
            }
        }
        if (!res) {
            const uint64_t evicted_bytes = check_vram_budget_and_evict(Dx12ResourceTracker::instance().latest_frame());
            uint64_t after_mb = cur_vram_mb;
            uint64_t after_priv_mb = cur_priv_mb;
            const uint64_t post_ms = GetTickCount64();
            if (evicted_bytes > 0ULL || (post_ms - last_ms) >= 100ULL) {
                after_mb = Dx12ContextManager::instance().query_vram_usage_mb();
                PROCESS_MEMORY_COUNTERS_EX pmc{};
                pmc.cb = sizeof(pmc);
                if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
                    after_priv_mb = static_cast<uint64_t>(pmc.PrivateUsage / (1024ULL * 1024ULL));
                }
                g_vram_cache_mb.store(after_mb, std::memory_order_relaxed);
                g_priv_cache_mb.store(after_priv_mb, std::memory_order_relaxed);
                g_vram_cache_ms.store(post_ms, std::memory_order_relaxed);
                last_ms = post_ms;
            }
            const bool is_small_buf =
                (native_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) &&
                (info.SizeInBytes <= 8ULL * 1024ULL * 1024ULL);
            const bool is_uav_buf =
                (native_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) &&
                ((native_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0);
            const uint64_t eff_priv_cap = is_rt_or_ds
                ? kPrivRamRtHardPromoteMb
                : (is_uav_buf ? kPrivRamUavBufHardMb
                              : (is_small_buf ? kPrivRamSmallBufHardMb : kPrivRamHardPromoteMb));
            note_priv_peak(after_priv_mb);
            if (after_priv_mb + req_mb > kPrivRamUavBufHardMb || after_priv_mb > kPrivRamUavBufHardMb) {
                priv_over_uav_cap_hits_.fetch_add(1u, std::memory_order_relaxed);
            }
            if (after_mb + req_mb > vram_budget_mb_ || after_priv_mb + req_mb > eff_priv_cap) {
                // Cumulative per-category counters: ALWAYS incremented, never gated by the 12-warning cap.
                if (is_rt_or_ds) {
                    skip_rt_ds_.fetch_add(1u, std::memory_order_relaxed);
                } else if (is_uav_buf) {
                    skip_uav_.fetch_add(1u, std::memory_order_relaxed);
                } else if (native_desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
                    skip_buf_.fetch_add(1u, std::memory_order_relaxed);
                } else {
                    skip_tex_.fetch_add(1u, std::memory_order_relaxed);
                }
                if (is_uav_buf) {
                    // Dedicated rate-limited notice with its own quota (separate from the 12 rt_ds warnings).
                    static std::atomic<uint32_t> s_skip_uav_logs{0};
                    if (s_skip_uav_logs.fetch_add(1u, std::memory_order_relaxed) < 8u) {
                        spdlog::warn("[Dx12Memory] SKIP_UAV_PROMOTE ({} MB): VRAM {} / {} MB, PrivRAM {} / {} MB (uav cap {} MB)",
                                     req_mb, after_mb, vram_budget_mb_, after_priv_mb, eff_priv_cap, kPrivRamUavBufHardMb);
                    }
                }
                static std::atomic<uint32_t> cap_warn{0};
                if (cap_warn.fetch_add(1, std::memory_order_relaxed) < 12) {
                    spdlog::warn("[Dx12Memory] Skipping promotion ({} MB, rt_ds={}, buf={}, uav={}): VRAM {} / {} MB, PrivRAM {} / {} MB",
                                 req_mb, is_rt_or_ds ? 1 : 0, is_small_buf ? 1 : 0, is_uav_buf ? 1 : 0,
                                 after_mb, vram_budget_mb_, after_priv_mb, eff_priv_cap);
                }
                return nullptr;
            }
            cur_vram_mb = after_mb;
            cur_priv_mb = after_priv_mb;
        }
    }

    if (!res && eligible_for_slab) {
        const bool allow_new_slab = (cur_vram_mb + 64ULL <= vram_budget_mb_) &&
                                    (cur_priv_mb + 64ULL <= kPrivRamHardPromoteMb);
        std::lock_guard slk(slab_mtx_);
        res = try_alloc_from_default_slab_locked(
            ctx.device, native_desc, initial_state, info.SizeInBytes, align, allow_new_slab);
    }

    if (!res) {
        D3D12_HEAP_PROPERTIES hp{};
        hp.Type = D3D12_HEAP_TYPE_DEFAULT;
        hp.CreationNodeMask = 1;
        hp.VisibleNodeMask = 1;

        D3D12_CLEAR_VALUE opt_clear{};
        const D3D12_CLEAR_VALUE* p_clear = nullptr;
        if (native_desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
            (native_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) != 0) {
            switch (native_desc.Format) {
                case DXGI_FORMAT_R8G8B8A8_TYPELESS:
                    opt_clear.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                    p_clear = &opt_clear;
                    break;
                case DXGI_FORMAT_B8G8R8A8_TYPELESS:
                    opt_clear.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                    p_clear = &opt_clear;
                    break;
                case DXGI_FORMAT_R8G8B8A8_UNORM:
                case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
                case DXGI_FORMAT_B8G8R8A8_UNORM:
                case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
                case DXGI_FORMAT_R10G10B10A2_UNORM:
                case DXGI_FORMAT_R16G16B16A16_FLOAT:
                case DXGI_FORMAT_R11G11B10_FLOAT:
                case DXGI_FORMAT_R32G32B32A32_FLOAT:
                case DXGI_FORMAT_R16G16_FLOAT:
                case DXGI_FORMAT_R8G8_UNORM:
                case DXGI_FORMAT_R8_UNORM:
                case DXGI_FORMAT_A8_UNORM:
                    opt_clear.Format = native_desc.Format;
                    p_clear = &opt_clear;
                    break;
                default:
                    break;
            }
        } else if (native_desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
                   (native_desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) != 0) {
            switch (native_desc.Format) {
                case DXGI_FORMAT_R32G8X24_TYPELESS:
                case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
                    opt_clear.Format = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
                    opt_clear.DepthStencil.Depth = 0.0f;
                    opt_clear.DepthStencil.Stencil = 0u;
                    p_clear = &opt_clear;
                    break;
                case DXGI_FORMAT_R32_TYPELESS:
                case DXGI_FORMAT_D32_FLOAT:
                    opt_clear.Format = DXGI_FORMAT_D32_FLOAT;
                    opt_clear.DepthStencil.Depth = 0.0f;
                    opt_clear.DepthStencil.Stencil = 0u;
                    p_clear = &opt_clear;
                    break;
                case DXGI_FORMAT_R24G8_TYPELESS:
                case DXGI_FORMAT_D24_UNORM_S8_UINT:
                    opt_clear.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
                    opt_clear.DepthStencil.Depth = 0.0f;
                    opt_clear.DepthStencil.Stencil = 0u;
                    p_clear = &opt_clear;
                    break;
                case DXGI_FORMAT_R16_TYPELESS:
                case DXGI_FORMAT_D16_UNORM:
                    opt_clear.Format = DXGI_FORMAT_D16_UNORM;
                    opt_clear.DepthStencil.Depth = 0.0f;
                    opt_clear.DepthStencil.Stencil = 0u;
                    p_clear = &opt_clear;
                    break;
                default:
                    break;
            }
        }

        const HRESULT hr = ctx.device->CreateCommittedResource(
            &hp, D3D12_HEAP_FLAG_NONE, &native_desc, initial_state, p_clear, IID_PPV_ARGS(&res));
        if (FAILED(hr) || !res) {
            const HRESULT dev_reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : S_OK;
            const bool is_fatal_hr = (hr == E_OUTOFMEMORY ||
                                      hr == DXGI_ERROR_DEVICE_REMOVED ||
                                      hr == DXGI_ERROR_DEVICE_RESET ||
                                      FAILED(dev_reason));
            static std::atomic<uint32_t> s_create_def_fail_logs{0};
            if (s_create_def_fail_logs.fetch_add(1u, std::memory_order_relaxed) < 16u) {
                if (is_fatal_hr) {
                    spdlog::error("[Dx12Memory] CreateCommittedResource(DEFAULT) FAILED hr=0x{:08X} dev_reason=0x{:08X} dim={} {}x{} fmt={} flags=0x{:X} req_mb={} VRAM={} MB PrivRAM={} MB",
                                  static_cast<uint32_t>(hr), static_cast<uint32_t>(dev_reason),
                                  static_cast<uint32_t>(native_desc.Dimension),
                                  static_cast<unsigned long long>(native_desc.Width), native_desc.Height,
                                  static_cast<uint32_t>(native_desc.Format),
                                  static_cast<uint32_t>(native_desc.Flags),
                                  req_mb, cur_vram_mb, cur_priv_mb);
                    if (auto lg = spdlog::default_logger()) lg->flush();
                } else {
                    spdlog::warn("[Dx12Memory] CreateCommittedResource(DEFAULT) FAILED hr=0x{:08X} dev_reason=0x{:08X} dim={} {}x{} fmt={} flags=0x{:X} req_mb={} VRAM={} MB PrivRAM={} MB",
                                 static_cast<uint32_t>(hr), static_cast<uint32_t>(dev_reason),
                                 static_cast<uint32_t>(native_desc.Dimension),
                                 static_cast<unsigned long long>(native_desc.Width), native_desc.Height,
                                 static_cast<uint32_t>(native_desc.Format),
                                 static_cast<uint32_t>(native_desc.Flags),
                                 req_mb, cur_vram_mb, cur_priv_mb);
                }
            }
            return nullptr;
        }
    }

    promoted_resource_count_.fetch_add(1, std::memory_order_relaxed);
    promoted_vram_bytes_.fetch_add(info.SizeInBytes, std::memory_order_relaxed);
    if (out_allocated_bytes) *out_allocated_bytes = info.SizeInBytes;
    return res;
}

ID3D12Resource* Dx12MemoryManager::create_staging_buffer(uint64_t size_bytes,
                                                         D3D12_HEAP_TYPE heap_type,
                                                         D3D12_RESOURCE_STATES initial_state) {
    const auto& ctx = Dx12ContextManager::instance().ctx();
    if (!ctx.valid || !ctx.device || size_bytes == 0) return nullptr;

    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = heap_type;
    hp.CreationNodeMask = 1;
    hp.VisibleNodeMask = 1;

    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = align_up(size_bytes, 256ULL);
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.Format = DXGI_FORMAT_UNKNOWN;
    rd.SampleDesc = {1, 0};
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    ID3D12Resource* res = nullptr;
    const HRESULT hr = ctx.device->CreateCommittedResource(
        &hp, D3D12_HEAP_FLAG_NONE, &rd, initial_state, nullptr, IID_PPV_ARGS(&res));
    if (FAILED(hr) || !res) {
        const HRESULT dev_reason = ctx.device ? ctx.device->GetDeviceRemovedReason() : S_OK;
        const bool is_fatal_hr = (hr == E_OUTOFMEMORY ||
                                  hr == DXGI_ERROR_DEVICE_REMOVED ||
                                  hr == DXGI_ERROR_DEVICE_RESET ||
                                  FAILED(dev_reason));
        const uint64_t req_mb = (rd.Width + (1024ULL * 1024ULL - 1ULL)) / (1024ULL * 1024ULL);
        const uint64_t cur_vram_mb = g_vram_cache_mb.load(std::memory_order_relaxed);
        const uint64_t cur_priv_mb = g_priv_cache_mb.load(std::memory_order_relaxed);
        static std::atomic<uint32_t> s_create_stg_fail_logs{0};
        if (s_create_stg_fail_logs.fetch_add(1u, std::memory_order_relaxed) < 16u) {
            if (is_fatal_hr) {
                spdlog::error("[Dx12Memory] CreateCommittedResource(STAGING heap={}) FAILED hr=0x{:08X} dev_reason=0x{:08X} dim={} {}x{} fmt={} flags=0x{:X} req_mb={} VRAM={} MB PrivRAM={} MB",
                              static_cast<uint32_t>(heap_type),
                              static_cast<uint32_t>(hr), static_cast<uint32_t>(dev_reason),
                              static_cast<uint32_t>(rd.Dimension),
                              static_cast<unsigned long long>(rd.Width), rd.Height,
                              static_cast<uint32_t>(rd.Format), static_cast<uint32_t>(rd.Flags),
                              req_mb, cur_vram_mb, cur_priv_mb);
                if (auto lg = spdlog::default_logger()) lg->flush();
            } else {
                spdlog::warn("[Dx12Memory] CreateCommittedResource(STAGING heap={}) FAILED hr=0x{:08X} dev_reason=0x{:08X} dim={} {}x{} fmt={} flags=0x{:X} req_mb={} VRAM={} MB PrivRAM={} MB",
                             static_cast<uint32_t>(heap_type),
                             static_cast<uint32_t>(hr), static_cast<uint32_t>(dev_reason),
                             static_cast<uint32_t>(rd.Dimension),
                             static_cast<unsigned long long>(rd.Width), rd.Height,
                             static_cast<uint32_t>(rd.Format), static_cast<uint32_t>(rd.Flags),
                             req_mb, cur_vram_mb, cur_priv_mb);
            }
        }
        return nullptr;
    }
    return res;
}

bool Dx12MemoryManager::is_small_buf_priv_pressured() const noexcept {
    if (g_vram_cache_ms.load(std::memory_order_relaxed) == 0ULL) return false;
    return g_priv_cache_mb.load(std::memory_order_relaxed) >= kPrivRamSmallBufHardMb;
}

uint64_t Dx12MemoryManager::check_vram_budget_and_evict(uint64_t current_frame) {
    if (!initialized_.load(std::memory_order_acquire)) return 0ULL;
    last_budget_check_frame_ = current_frame;

    const uint64_t used_mb = Dx12ContextManager::instance().query_vram_usage_mb();
    vram_last_mb_.store(used_mb, std::memory_order_relaxed);
    uint64_t prev_peak = vram_peak_mb_.load(std::memory_order_relaxed);
    while (used_mb > prev_peak &&
           !vram_peak_mb_.compare_exchange_weak(prev_peak, used_mb, std::memory_order_relaxed)) {
    }

    const uint64_t threshold_mb = (vram_budget_mb_ * 85ULL) / 100ULL;
    uint64_t priv_mb = 0ULL;
    uint64_t rss_mb = 0ULL;
    uint64_t priv_ws_mb = 0ULL;
    uint64_t shared_commit_mb = 0ULL;
    bool has_ex2_ws = false;
    struct MendozaProcessMemoryCountersEx2 {
        DWORD  cb;
        DWORD  PageFaultCount;
        SIZE_T PeakWorkingSetSize;
        SIZE_T WorkingSetSize;
        SIZE_T QuotaPeakPagedPoolUsage;
        SIZE_T QuotaPagedPoolUsage;
        SIZE_T QuotaPeakNonPagedPoolUsage;
        SIZE_T QuotaNonPagedPoolUsage;
        SIZE_T PagefileUsage;
        SIZE_T PeakPagefileUsage;
        SIZE_T PrivateUsage;
        SIZE_T PrivateWorkingSetSize;
        SIZE_T SharedCommitUsage;
    };
    MendozaProcessMemoryCountersEx2 pmc2{};
    pmc2.cb = sizeof(pmc2);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc2), sizeof(pmc2))) {
        priv_mb          = static_cast<uint64_t>(pmc2.PrivateUsage / (1024ULL * 1024ULL));
        rss_mb           = static_cast<uint64_t>(pmc2.WorkingSetSize / (1024ULL * 1024ULL));
        priv_ws_mb       = static_cast<uint64_t>(pmc2.PrivateWorkingSetSize / (1024ULL * 1024ULL));
        shared_commit_mb = static_cast<uint64_t>(pmc2.SharedCommitUsage / (1024ULL * 1024ULL));
        has_ex2_ws       = true;
    } else {
        PROCESS_MEMORY_COUNTERS_EX pmc{};
        pmc.cb = sizeof(pmc);
        if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
            priv_mb = static_cast<uint64_t>(pmc.PrivateUsage / (1024ULL * 1024ULL));
            rss_mb  = static_cast<uint64_t>(pmc.WorkingSetSize / (1024ULL * 1024ULL));
        }
    }
    MEMORYSTATUSEX ms_now{};
    ms_now.dwLength = sizeof(ms_now);
    uint64_t avail_pf_mb = 0ULL;
    uint64_t avail_phys_mb = 0ULL;
    if (GlobalMemoryStatusEx(&ms_now)) {
        avail_pf_mb   = ms_now.ullAvailPageFile / (1024ULL * 1024ULL);
        avail_phys_mb = ms_now.ullAvailPhys / (1024ULL * 1024ULL);
    }
    g_vram_cache_mb.store(used_mb, std::memory_order_relaxed);
    if (priv_mb > 0ULL) {
        g_priv_cache_mb.store(priv_mb, std::memory_order_relaxed);
    }
    g_vram_cache_ms.store(GetTickCount64(), std::memory_order_relaxed);

    const uint64_t eff_ram_mb = (std::max)(priv_mb, rss_mb);
    const bool vram_pressure = (used_mb > threshold_mb);
    const bool ram_pressure  = (eff_ram_mb > 13000ULL);
    if (!vram_pressure && !ram_pressure) return 0ULL;

    // Cooldown prevents thrashing deferred-retired resources every frame while in-flight frames drain.
    static std::atomic<uint64_t> s_last_evict_frame{0};
    static std::atomic<uint64_t> s_last_ws_trim_ms{0};
    static std::atomic<uint64_t> s_last_emergency_ws_ms{0};
    const bool low_phys = (avail_phys_mb > 0ULL && avail_phys_mb < 3072ULL);
    const bool rss_high = (rss_mb > 14800ULL) || low_phys;
    const bool critical_pressure = (used_mb > (vram_budget_mb_ * 92ULL) / 100ULL) ||
                                   (eff_ram_mb > 14400ULL) ||
                                   rss_high;

    // Controlled working-set trim on duplicate/cold views (canonical 16 GiB view + ro pipeline cache)
    // evaluated before eviction cooldown (already rate-limited by 5s / 15s wall-clock timers).
    uint64_t ws_trimmed_mb = 0ULL;
    uint64_t rss_after_trim_mb = rss_mb;
    if (rss_high) {
        const uint64_t now_ms = GetTickCount64();
        const uint64_t prev_ms = s_last_ws_trim_ms.load(std::memory_order_relaxed);
        if (prev_ms == 0ULL || (now_ms >= prev_ms && (now_ms - prev_ms) >= 5000ULL)) {
            s_last_ws_trim_ms.store(now_ms, std::memory_order_relaxed);
            const uint64_t t_canon = mendoza::os::trim_phys_canon_working_set();
            const uint64_t t_pipe  = Dx12PipelineManager::instance().trim_pipeline_library_working_set();
            ws_trimmed_mb = (t_canon + t_pipe) / (1024ULL * 1024ULL);
            PROCESS_MEMORY_COUNTERS_EX pmc_post{};
            pmc_post.cb = sizeof(pmc_post);
            if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc_post), sizeof(pmc_post))) {
                rss_after_trim_mb = static_cast<uint64_t>(pmc_post.WorkingSetSize / (1024ULL * 1024ULL));
            }
            if (GlobalMemoryStatusEx(&ms_now)) {
                avail_pf_mb   = ms_now.ullAvailPageFile / (1024ULL * 1024ULL);
                avail_phys_mb = ms_now.ullAvailPhys / (1024ULL * 1024ULL);
            }
            // Host physical RAM / RSS ceiling safety valve (rate-limited to once every 15 s).
            if ((avail_phys_mb > 0ULL && avail_phys_mb < 2048ULL) || (rss_after_trim_mb >= 15200ULL)) {
                const uint64_t prev_em = s_last_emergency_ws_ms.load(std::memory_order_relaxed);
                if (prev_em == 0ULL || (now_ms >= prev_em && (now_ms - prev_em) >= 15000ULL)) {
                    s_last_emergency_ws_ms.store(now_ms, std::memory_order_relaxed);
                    EmptyWorkingSet(GetCurrentProcess());
                    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc_post), sizeof(pmc_post))) {
                        rss_after_trim_mb = static_cast<uint64_t>(pmc_post.WorkingSetSize / (1024ULL * 1024ULL));
                    }
                    if (GlobalMemoryStatusEx(&ms_now)) {
                        avail_pf_mb   = ms_now.ullAvailPageFile / (1024ULL * 1024ULL);
                        avail_phys_mb = ms_now.ullAvailPhys / (1024ULL * 1024ULL);
                    }
                }
            }
        }
    }

    const uint64_t cooldown_frames = critical_pressure ? 5ULL : 15ULL;
    const uint64_t last_ef = s_last_evict_frame.load(std::memory_order_relaxed);
    if (last_ef != 0 && current_frame >= last_ef && (current_frame - last_ef) < cooldown_frames) {
        return 0ULL;
    }

    if (!Dx12CommandExecutor::instance().is_cmd_list_recording()) {
        Dx12ResourceTracker::instance().drain_retired_deferred(current_frame);
    }

    const bool ram_aggressive = (eff_ram_mb > 13900ULL);
    const uint64_t cold_age = rss_high ? 10ULL : (critical_pressure ? 16ULL : (ram_aggressive ? 30ULL : kLruColdFrameAge));
    uint64_t target_reclaim_bytes = 0ULL;
    if (vram_pressure) {
        target_reclaim_bytes =
            ((used_mb - (vram_budget_mb_ * 75ULL) / 100ULL) + 64ULL) * 1024ULL * 1024ULL;
    }
    if (ram_pressure) {
        const uint64_t ram_excess_mb = (eff_ram_mb > 12800ULL) ? (eff_ram_mb - 12800ULL) : 256ULL;
        const uint64_t ram_target = (ram_excess_mb + 128ULL) * 1024ULL * 1024ULL;
        target_reclaim_bytes = std::max(target_reclaim_bytes, ram_target);
    }
    const uint64_t alias_max_age = rss_high ? 6ULL : (critical_pressure ? 8ULL : 30ULL);
    const uint64_t alias_target_bytes = rss_high
        ? (48ULL * 1024ULL * 1024ULL)
        : (critical_pressure ? (64ULL * 1024ULL * 1024ULL) : (128ULL * 1024ULL * 1024ULL));
    const uint64_t alias_freed_bytes = trim_alias_gpu_buf_cache(
        current_frame, alias_max_age, alias_target_bytes);
    uint64_t freed_count = 0;
    const uint64_t freed_bytes = Dx12ResourceTracker::instance().evict_cold_resources_lru(
        current_frame, cold_age, target_reclaim_bytes, &freed_count);

    // Always advance cooldown even if nothing cold was found, so we don't re-scan the tracker every alloc.
    s_last_evict_frame.store(current_frame, std::memory_order_relaxed);
    const uint64_t total_freed = freed_bytes + alias_freed_bytes;
    if (freed_count > 0 || alias_freed_bytes > 0) {
        eviction_runs_.fetch_add(1, std::memory_order_relaxed);
        evicted_resources_.fetch_add(freed_count, std::memory_order_relaxed);
        evicted_bytes_.fetch_add(total_freed, std::memory_order_relaxed);
    }
    const bool emit_breakdown = (priv_mb > 15500ULL || rss_mb > 15500ULL || low_phys || ws_trimmed_mb > 0ULL);
    if (freed_count > 0 || alias_freed_bytes > 0 || emit_breakdown) {
        if (emit_breakdown) {
            const auto tb = Dx12ResourceTracker::instance().get_memory_breakdown_snapshot();
            const auto gb = mendoza::os::get_guest_memory_breakdown();
            const uint64_t alias_mb = get_alias_gpu_total_bytes() / (1024ULL * 1024ULL);
            const uint64_t nonlocal_mb = Dx12ContextManager::instance().query_nonlocal_vram_usage_mb();
            const uint64_t pipe_mb = Dx12PipelineManager::instance().pipeline_cache_bytes() / (1024ULL * 1024ULL);
            const uint64_t shared_ws_mb = (has_ex2_ws && rss_mb >= priv_ws_mb) ? (rss_mb - priv_ws_mb) : 0ULL;
            spdlog::info("[Dx12Memory] Pressure VRAM={} MB (thr={} MB) PrivRAM={} MB RSS={} MB (post={} MB priv_ws={} MB sh_ws={} MB sh_cmt={} MB ws_trim={} MB age={}f) -> LRU deferred-evicted {} resources ({:.1f} MB) + alias ({:.1f} MB) | deferred_native({}/{:.1f}MB) deferred_free({}/{:.1f}MB) uma_state({:.1f}MB) alias({}MB) nonlocal_vram({}MB) guest_phys({}MB[alloc={}MB map={}MB uni={}MB]) pipeline_cache({}MB) avail_pf({}MB) AvailPhys={}MB",
                         used_mb, threshold_mb, priv_mb, rss_mb, rss_after_trim_mb,
                         static_cast<unsigned long long>(priv_ws_mb),
                         static_cast<unsigned long long>(shared_ws_mb),
                         static_cast<unsigned long long>(shared_commit_mb),
                         static_cast<unsigned long long>(ws_trimmed_mb),
                         cold_age, freed_count,
                         static_cast<double>(freed_bytes) / (1024.0 * 1024.0),
                         static_cast<double>(alias_freed_bytes) / (1024.0 * 1024.0),
                         static_cast<unsigned long long>(tb.deferred_native_count),
                         static_cast<double>(tb.deferred_native_bytes) / (1024.0 * 1024.0),
                         static_cast<unsigned long long>(tb.deferred_free_count),
                         static_cast<double>(tb.deferred_free_bytes) / (1024.0 * 1024.0),
                         static_cast<double>(tb.uma_sync_metadata_bytes) / (1024.0 * 1024.0),
                         static_cast<unsigned long long>(alias_mb),
                         static_cast<unsigned long long>(nonlocal_mb),
                         static_cast<unsigned long long>(gb.phys_committed_bytes / (1024ULL * 1024ULL)),
                         static_cast<unsigned long long>(gb.phys_allocated_bytes / (1024ULL * 1024ULL)),
                         static_cast<unsigned long long>(gb.phys_mapped_bytes / (1024ULL * 1024ULL)),
                         static_cast<unsigned long long>(gb.unified_allocated_bytes / (1024ULL * 1024ULL)),
                         static_cast<unsigned long long>(pipe_mb),
                         static_cast<unsigned long long>(avail_pf_mb),
                         static_cast<unsigned long long>(avail_phys_mb));
        } else {
            spdlog::info("[Dx12Memory] Pressure VRAM={} MB (thr={} MB) PrivRAM={} MB RSS={} MB AvailPhys={} MB (age={}f) -> LRU deferred-evicted {} resources ({:.1f} MB) + alias ({:.1f} MB)",
                         used_mb, threshold_mb, priv_mb, rss_mb,
                         static_cast<unsigned long long>(avail_phys_mb),
                         cold_age, freed_count,
                         static_cast<double>(freed_bytes) / (1024.0 * 1024.0),
                         static_cast<double>(alias_freed_bytes) / (1024.0 * 1024.0));
        }
    }
    return total_freed;
}

void Dx12MemoryManager::record_guest_upload_alloc(size_t bytes) {
    guest_upload_allocs_.fetch_add(1, std::memory_order_relaxed);
    guest_upload_bytes_.fetch_add(bytes, std::memory_order_relaxed);
}

void Dx12MemoryManager::note_alias_buf_create_fail() {
    alias_buf_create_fails_.fetch_add(1u, std::memory_order_relaxed);
}

Dx12PromotionTelemetry Dx12MemoryManager::get_promotion_telemetry() const {
    Dx12PromotionTelemetry t{};
    t.skip_rt_ds             = skip_rt_ds_.load(std::memory_order_relaxed);
    t.skip_uav               = skip_uav_.load(std::memory_order_relaxed);
    t.skip_buf               = skip_buf_.load(std::memory_order_relaxed);
    t.skip_tex               = skip_tex_.load(std::memory_order_relaxed);
    t.priv_over_uav_cap_hits = priv_over_uav_cap_hits_.load(std::memory_order_relaxed);
    t.priv_peak_seen_mb      = priv_peak_seen_mb_.load(std::memory_order_relaxed);
    t.alias_buf_create_fails = alias_buf_create_fails_.load(std::memory_order_relaxed);
    return t;
}

std::string Dx12MemoryManager::format_promotion_telemetry(const Dx12PromotionTelemetry& t) {
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "skip(rt=%llu uav=%llu buf=%llu tex=%llu priv_over16050=%llu priv_max=%llu) alias_fail=%llu",
                  static_cast<unsigned long long>(t.skip_rt_ds),
                  static_cast<unsigned long long>(t.skip_uav),
                  static_cast<unsigned long long>(t.skip_buf),
                  static_cast<unsigned long long>(t.skip_tex),
                  static_cast<unsigned long long>(t.priv_over_uav_cap_hits),
                  static_cast<unsigned long long>(t.priv_peak_seen_mb),
                  static_cast<unsigned long long>(t.alias_buf_create_fails));
    return std::string(buf);
}

Dx12MemoryStats Dx12MemoryManager::get_stats() const {
    Dx12MemoryStats st{};
    {
        std::lock_guard lk(mtx_);
        st.upload_ring_size_bytes = upload_ring_size_;
        st.vram_budget_mb = vram_budget_mb_;
        st.zero_copy_section_opt_in = zero_copy_section_opt_in_;
    }
    {
        std::lock_guard slk(slab_mtx_);
        st.default_heap_count = default_slabs_.size();
        for (const auto& s : default_slabs_) st.default_heap_bytes += s.size_bytes;
    }
    st.upload_alloc_count = upload_alloc_count_.load(std::memory_order_relaxed);
    st.upload_bytes_total = upload_bytes_total_.load(std::memory_order_relaxed);
    st.upload_overflow_count = upload_overflow_count_.load(std::memory_order_relaxed);
    st.upload_wrap_count = upload_wrap_count_.load(std::memory_order_relaxed);
    st.upload_idle_reset_count = upload_idle_reset_count_.load(std::memory_order_relaxed);
    st.upload_fence_stalls = upload_fence_stalls_.load(std::memory_order_relaxed);
    st.guest_upload_allocs = guest_upload_allocs_.load(std::memory_order_relaxed);
    st.guest_upload_bytes = guest_upload_bytes_.load(std::memory_order_relaxed);
    st.promoted_resource_count = promoted_resource_count_.load(std::memory_order_relaxed);
    st.promoted_vram_bytes = promoted_vram_bytes_.load(std::memory_order_relaxed);
    st.eviction_runs = eviction_runs_.load(std::memory_order_relaxed);
    st.evicted_resources = evicted_resources_.load(std::memory_order_relaxed);
    st.evicted_bytes = evicted_bytes_.load(std::memory_order_relaxed);
    st.vram_last_mb = vram_last_mb_.load(std::memory_order_relaxed);
    st.vram_peak_mb = vram_peak_mb_.load(std::memory_order_relaxed);
    return st;
}

} // namespace mendoza::gpu

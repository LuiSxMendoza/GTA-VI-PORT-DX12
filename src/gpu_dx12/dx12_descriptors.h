#pragma once
// ============================================================================
//  Mendoza | GTA VI — DX12 SM 6.6 Global Bindless Descriptor Heaps (Fase M2)
//  - Shader-visible CBV_SRV_UAV heap: 524,288 slots
//      slot 0                  : permanent valid null descriptor
//      [1 .. 65,535]           : per-frame dynamic ring (65,535 slots, 16-bit safe)
//      [65,536 .. 524,287]     : persistent pool with generational free-list (458,752 slots)
//  - Shader-visible SAMPLER heap: 2,048 slots (slot 0 = null/default, deduped)
//  - Global Root Signature: CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED |
//                           SAMPLER_HEAP_DIRECTLY_INDEXED
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace mendoza::gpu {

constexpr uint32_t kGuestDescMagicMask = 0xFFFFFFF0u;
constexpr uint32_t kGuestDescMagicBase = 0x4D445340u; // 'MDS@' | kind (0x0..0xF)

// Single-DWORD User SGPR packed descriptor tags (survive RDNA2 s[n+1] overwrites
// such as `s_mov_b32 s9, 0` or `s_or_b32 s1, s9, 0x10000` when shaders build V#/ptrs).
constexpr uint32_t kPackedSgprMask     = 0xFFF80000u;
constexpr uint32_t kPackedSgprBufSrv   = 0xAD400000u; // 19-bit slot (0..524287)
constexpr uint32_t kPackedSgprBufUav   = 0xAD480000u; // 19-bit slot (0..524287)
constexpr uint32_t kPackedSgprSlotMask = 0x0007FFFFu;

constexpr uint32_t make_packed_sgpr_buf_srv(uint32_t slot) {
    return kPackedSgprBufSrv | (slot & kPackedSgprSlotMask);
}

constexpr uint32_t make_packed_sgpr_buf_uav(uint32_t slot) {
    return kPackedSgprBufUav | (slot & kPackedSgprSlotMask);
}

enum class GuestDescKind : uint32_t {
    Null    = 0x0u,
    Srv     = 0x1u,
    Uav     = 0x2u,
    Cbv     = 0x3u,
    Sampler = 0x4u,
    Rtv     = 0x5u,
    Dsv     = 0x6u,
    Slot70  = 0x7u,
    RawBuf        = 0x8u,
    RawImg        = 0x9u,
    ImgUav        = 0xAu,
    Img3dSrv      = 0xBu,
    Img2dArraySrv = 0xCu,
    Img1dSrv      = 0xDu,
};

constexpr uint32_t make_guest_desc_magic(GuestDescKind kind) {
    return kGuestDescMagicBase | (static_cast<uint32_t>(kind) & 0x0Fu);
}

constexpr bool has_valid_guest_desc_magic(uint32_t magic_kind) {
    return (magic_kind & kGuestDescMagicMask) == kGuestDescMagicBase;
}

/// 32-byte self-describing guest descriptor written into dest.ptr
/// (travels intact across RAGE vmovups 32B copies into bindless CBV tables).
struct alignas(8) MendozaGuestDesc {
    uint32_t magic_kind     = 0; // 0x4D445340 | GuestDescKind
    uint32_t heap_idx       = 0; // slot in global CBV_SRV_UAV or SAMPLER heap (0 = null)
    uint64_t gpu_va         = 0; // 48-bit guest GPU VA
    uint64_t resource_ptr   = 0; // MendozaResourceX* (or 0)
    uint64_t aux_stride_fmt = 0; // low 32: DXGI_FORMAT; high 32: stride/width/flags
};
static_assert(sizeof(MendozaGuestDesc) == 32, "MendozaGuestDesc must be exactly 32 bytes");

struct Dx12DescriptorStats {
    uint32_t cbv_srv_uav_capacity   = 0;
    uint32_t persistent_capacity    = 0;
    uint32_t dynamic_ring_capacity  = 0;
    uint32_t sampler_capacity       = 0;
    uint32_t persistent_allocated   = 0;
    uint32_t persistent_free_count  = 0;
    uint32_t dynamic_peak_used      = 0;
    uint32_t sampler_allocated      = 0;
    uint64_t srv_created            = 0;
    uint64_t uav_created            = 0;
    uint64_t cbv_created            = 0;
    uint64_t sampler_created        = 0;
    uint64_t sampler_dedup_hits     = 0;
    uint64_t slot70_created         = 0;
    uint64_t raw_fallback_promoted  = 0;
    uint64_t raw_fallback_cache_hit = 0;
    uint64_t invalid_guest_desc     = 0;
    bool     global_rs_ready        = false;
    bool     sm66_bindless_ready    = false;
};

class Dx12DescriptorManager {
public:
    static constexpr uint32_t kCbvSrvUavTotalSlots   = 524288u;
    static constexpr uint32_t kDynamicRingStart      = 1u;      // [1 .. 65535] (16-bit safe under RDNA2 V# stride masks)
    static constexpr uint32_t kDynamicRingCount      = 65535u;
    static constexpr uint32_t kPersistentSlotStart   = 65536u;  // [65536 .. 524287] (458 752 slots)
    static constexpr uint32_t kPersistentSlotLimit   = 524288u;
    static constexpr uint32_t kSamplerTotalSlots     = 2048u;   // slot 0 = permanent null/default

    static Dx12DescriptorManager& instance();

    bool initialize();
    void shutdown();

    /// Update per-frame peak telemetry and recycle GPU-completed dynamic ring spans (non-blocking).
    void begin_frame(uint64_t frame_id);

    /// Commit currently open dynamic ring allocations to a submitted GPU fence value.
    void commit_dynamic_span(uint64_t fence_value);

    /// Recycle dynamic ring spans whose fence_value <= completed_fence.
    void recycle_completed_dynamic(uint64_t completed_fence);

    [[nodiscard]] uint64_t dynamic_wrap_epoch() const noexcept {
        return dyn_wrap_epoch_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint32_t dynamic_open_count() const noexcept {
        return dyn_open_atomic_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint32_t dynamic_in_flight_count() const noexcept {
        return dyn_in_flight_atomic_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] uint64_t dynamic_fence_waits() const noexcept {
        return dyn_fence_waits_.load(std::memory_order_relaxed);
    }
    /// Log descriptor & dynamic ring telemetry without destroying COM heaps (safe for fast-exit).
    void log_stats_summary(const char* tag = "Shutdown") const;

    /// Bind both global shader-visible heaps on a native DX12 command list.
    void bind_global_heaps(ID3D12GraphicsCommandList* cl) const;

    /// Allocate a slot in the persistent region [65536..524287] (returns 0 on exhaustion).
    uint32_t alloc_persistent_slot();
    void     free_persistent_slot(uint32_t slot);

    /// Allocate a slot in the per-frame dynamic ring [1..65535] (16-bit safe, returns 0 on exhaustion).
    uint32_t alloc_dynamic_slot();

    /// Create or deduplicate a sampler in the global SAMPLER heap (returns [0..2047]).
    uint32_t get_or_create_sampler(const D3D12_SAMPLER_DESC* guest_desc);

    /// Write a native SRV/UAV/CBV into a specific slot of the global CBV_SRV_UAV heap.
    /// Automatically falls back to a valid null view if `native_res` is null or incompatible,
    /// keeping Debug Layer + GBV strictly at 0 errors.
    /// Returns the exact GuestDescKind actually written (or GuestDescKind::Null if fallback).
    GuestDescKind write_srv(uint32_t slot, ID3D12Resource* native_res, const D3D12_SHADER_RESOURCE_VIEW_DESC* desc);
    GuestDescKind write_uav(uint32_t slot, ID3D12Resource* native_res, const D3D12_UNORDERED_ACCESS_VIEW_DESC* desc);
    GuestDescKind write_cbv(uint32_t slot, ID3D12Resource* native_res, uint64_t byte_offset, uint32_t size_bytes);
    bool          write_raw_buffer_srv(uint32_t slot, ID3D12Resource* native_res, uint64_t byte_offset, uint32_t size_bytes);
    bool          write_raw_buffer_uav(uint32_t slot, ID3D12Resource* native_res, uint64_t byte_offset, uint32_t size_bytes);

    /// Write a safe null view (SRV or UAV) into an arbitrary slot (e.g., on LRU eviction).
    void          write_null_slot(uint32_t slot, bool is_uav) const;

    /// Validate a 32-byte MendozaGuestDesc before indexing ResourceDescriptorHeap / SamplerDescriptorHeap.
    /// Returns a safe slot index (redirects corrupt/OOB descriptors to null slot 0 and increments counter).
    uint32_t validate_guest_desc(const MendozaGuestDesc& desc, bool is_sampler);

    /// Record invalid guest descriptor (used by Slot70 / raw fallback decoder).
    void record_invalid_guest_desc();
    void record_slot70_created();
    void record_raw_fallback_hit(bool cache_hit);

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cbv_srv_uav_cpu(uint32_t slot) const;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE cbv_srv_uav_gpu(uint32_t slot) const;
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE sampler_cpu(uint32_t slot) const;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE sampler_gpu(uint32_t slot) const;

    [[nodiscard]] ID3D12DescriptorHeap* cbv_srv_uav_heap() const { return cbv_srv_uav_heap_; }
    [[nodiscard]] ID3D12DescriptorHeap* sampler_heap() const { return sampler_heap_; }
    [[nodiscard]] ID3D12RootSignature*  global_root_signature() const { return global_root_sig_; }
    [[nodiscard]] bool is_initialized() const { return initialized_.load(std::memory_order_acquire); }
    [[nodiscard]] uint64_t invalid_guest_desc_count() const {
        return invalid_guest_desc_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] Dx12DescriptorStats get_stats() const;

private:
    Dx12DescriptorManager() = default;
    ~Dx12DescriptorManager() = default;

    bool create_global_heaps(ID3D12Device10* dev);
    bool create_global_root_signature(ID3D12Device10* dev);
    void write_null_srv_at(ID3D12Device10* dev, uint32_t slot) const;
    void write_null_uav_at(ID3D12Device10* dev, uint32_t slot) const;
    void write_null_cbv_at(ID3D12Device10* dev, uint32_t slot) const;

    std::atomic<bool> initialized_{false};
    bool sm66_bindless_ready_ = false;

    ID3D12DescriptorHeap* cbv_srv_uav_heap_ = nullptr;
    ID3D12DescriptorHeap* sampler_heap_     = nullptr;
    ID3D12RootSignature*  global_root_sig_  = nullptr;

    uint32_t cbv_srv_uav_inc_ = 0;
    uint32_t sampler_inc_     = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE cbv_srv_uav_cpu_start_{};
    D3D12_GPU_DESCRIPTOR_HANDLE cbv_srv_uav_gpu_start_{};
    D3D12_CPU_DESCRIPTOR_HANDLE sampler_cpu_start_{};
    D3D12_GPU_DESCRIPTOR_HANDLE sampler_gpu_start_{};

    // Persistent allocator [kPersistentSlotStart..kPersistentSlotLimit)
    mutable std::mutex persist_mtx_;
    uint32_t persist_cursor_ = kPersistentSlotStart;
    std::vector<uint32_t> persist_free_list_;

    // Fence-tracked circular dynamic ring [kDynamicRingStart..kDynamicRingStart + kDynamicRingCount)
    struct DynInFlightSpan {
        uint32_t count       = 0;
        uint64_t fence_value = 0;
    };
    void recycle_completed_dynamic_locked(uint64_t completed_fence);
    mutable std::mutex          dyn_mtx_;
    uint32_t                    dyn_head_ = 0u;
    uint32_t                    dyn_used_in_flight_ = 0u;
    uint32_t                    dyn_open_count_ = 0u;
    std::deque<DynInFlightSpan> dyn_spans_;
    std::atomic<uint64_t>       dyn_wrap_epoch_{0};
    std::atomic<uint32_t>       dyn_frame_used_{0};
    std::atomic<uint32_t>       dyn_open_atomic_{0};
    std::atomic<uint32_t>       dyn_in_flight_atomic_{0};
    std::atomic<uint32_t>       dynamic_peak_used_{0};
    std::atomic<uint64_t>       dyn_fence_waits_{0};
    std::atomic<uint64_t>       dyn_wraps_{0};

    // Sampler deduplication [1..kSamplerTotalSlots)
    mutable std::mutex sampler_mtx_;
    uint32_t sampler_cursor_ = 1u;
    std::unordered_map<uint64_t, uint32_t> sampler_cache_;

    // Telemetry
    std::atomic<uint64_t> srv_created_{0};
    std::atomic<uint64_t> uav_created_{0};
    std::atomic<uint64_t> cbv_created_{0};
    std::atomic<uint64_t> sampler_created_{0};
    std::atomic<uint64_t> sampler_dedup_hits_{0};
    std::atomic<uint64_t> slot70_created_{0};
    std::atomic<uint64_t> raw_fallback_promoted_{0};
    std::atomic<uint64_t> raw_fallback_cache_hit_{0};
    std::atomic<uint64_t> invalid_guest_desc_{0};
};

} // namespace mendoza::gpu

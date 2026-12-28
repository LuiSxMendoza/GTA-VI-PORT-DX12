#pragma once
// ============================================================================
//  Mendoza | GTA VI — DX12 Memory Manager (Fase M2)
//  Level 1: Persistent UPLOAD Ring Buffer with strict ID3D12Fence recycling.
//  Level 2: DEFAULT VRAM 64 MiB Slab Heap Pool + Lazy Promotion + LRU Eviction.
//  HARD RULE (M1-M2): OpenExistingHeapFromAddress on VirtualAlloc2 placeholders
//  is strictly forbidden; MENDOZA_DX12_ZERO_COPY_SECTION defaults to 0.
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
#include <string>
#include <vector>

namespace mendoza::gpu {

struct Dx12UploadSlice {
    ID3D12Resource* resource    = nullptr;
    uint64_t        offset      = 0;
    uint64_t        gpu_va      = 0;
    void*           cpu_ptr     = nullptr;
    size_t          size        = 0;
    bool            is_overflow = false;
};

struct Dx12MemoryStats {
    uint64_t upload_ring_size_bytes   = 0;
    uint64_t upload_alloc_count       = 0;
    uint64_t upload_bytes_total       = 0;
    uint64_t upload_overflow_count    = 0;
    uint64_t upload_wrap_count        = 0;
    uint64_t upload_idle_reset_count  = 0;
    uint64_t upload_fence_stalls      = 0;
    uint64_t guest_upload_allocs      = 0;
    uint64_t guest_upload_bytes       = 0;
    uint64_t default_heap_count       = 0;
    uint64_t default_heap_bytes       = 0;
    uint64_t promoted_resource_count  = 0;
    uint64_t promoted_vram_bytes      = 0;
    uint64_t eviction_runs            = 0;
    uint64_t evicted_resources        = 0;
    uint64_t evicted_bytes            = 0;
    uint64_t vram_budget_mb           = 7054;
    uint64_t vram_last_mb             = 0;
    uint64_t vram_peak_mb             = 0;
    bool     zero_copy_section_opt_in = false;
};

/// Cumulative promotion telemetry (process-wide atomics, never gated by log caps).
struct Dx12PromotionTelemetry {
    uint64_t skip_rt_ds            = 0; // promotions rejected: RT/DS
    uint64_t skip_uav              = 0; // promotions rejected: UAV buffer
    uint64_t skip_buf              = 0; // promotions rejected: other buffer
    uint64_t skip_tex              = 0; // promotions rejected: texture
    uint64_t priv_over_uav_cap_hits = 0; // promotions that observed PrivRAM over kPrivRamUavBufHardMb
    uint64_t priv_peak_seen_mb     = 0; // max PrivRAM (MB) observed by create_default_resource()
    uint64_t alias_buf_create_fails = 0; // [Dx12AliasBuf] CREATE FAILED (total)
};

/// Sanitize a guest Xbox Scarlett D3D12_RESOURCE_DESC into a PC-valid DX12 desc.
/// Returns false if the description is unusable for a native ID3D12Resource.
bool sanitize_dx12_resource_desc(const D3D12_RESOURCE_DESC& guest_desc,
                                 D3D12_RESOURCE_DESC& out_native_desc);

class Dx12MemoryManager {
public:
    static Dx12MemoryManager& instance();

    bool initialize(uint64_t vram_budget_mb = 7054,
                    uint64_t upload_ring_bytes = 128ULL * 1024ULL * 1024ULL);
    void shutdown();

    /// Recycle completed upload ring spans and deferred overflow buffers.
    void begin_frame(uint64_t frame_id);

    /// Sub-allocate linearly from the persistent UPLOAD ring buffer.
    /// Falls back to a fence-tracked overflow UPLOAD buffer if size > ring/2.
    Dx12UploadSlice allocate_upload(size_t size_bytes, size_t alignment = 256);

    /// Sub-allocate linearly from the persistent UPLOAD ring buffer ONLY.
    /// Performs at most one non-blocking recycle_completed_locked() retry; never
    /// allocates from overflow chunks and never waits on a GPU fence.
    Dx12UploadSlice try_allocate_upload_no_overflow(size_t size_bytes, size_t alignment = 256);

    /// Signal the upload fence on `queue` (defaults to DIRECT queue) and close
    /// the current frame's upload span so it can be recycled once GPU finishes.
    uint64_t signal_upload_fence(ID3D12CommandQueue* queue = nullptr);

    /// Non-blocking recycle of completed upload ring spans and overflow chunks.
    void recycle_completed_uploads();

    /// Bytes allocated from the persistent Upload Ring since the last signal_upload_fence().
    [[nodiscard]] uint64_t upload_unflushed_bytes() const noexcept {
        return upload_unflushed_bytes_.load(std::memory_order_relaxed);
    }

    /// Synchronously wait until all pending upload ring fences have completed.
    void flush_uploads_sync();

    /// Create a native DEFAULT-heap resource (placed in a 64 MiB slab when
    /// eligible, or committed fallback). Caller receives an owning ref.
    ID3D12Resource* create_default_resource(const D3D12_RESOURCE_DESC& guest_desc,
                                            D3D12_RESOURCE_STATES initial_state,
                                            uint64_t* out_allocated_bytes = nullptr);

    /// Create a native UPLOAD or READBACK committed buffer (caller owns ref).
    ID3D12Resource* create_staging_buffer(uint64_t size_bytes,
                                          D3D12_HEAP_TYPE heap_type,
                                          D3D12_RESOURCE_STATES initial_state);

    /// Check local VRAM/RAM usage against thresholds; evict cold resources
    /// from Dx12ResourceTracker when pressure exceeds threshold.
    /// Returns total bytes deferred-evicted (tracker + alias cache).
    uint64_t check_vram_budget_and_evict(uint64_t current_frame);

    /// Lock-free check (within 100 ms TTL) whether PrivRAM is at or above kPrivRamSmallBufHardMb.
    [[nodiscard]] bool is_small_buf_priv_pressured() const noexcept;

    /// Track guest AllocateUploadMemory (slot 148) telemetry.
    void record_guest_upload_alloc(size_t bytes);

    /// Count one [Dx12AliasBuf] CREATE FAILED (total counter, independent of the 8-warning cap).
    void note_alias_buf_create_fail();
    /// Cumulative promotion telemetry (atomics; independent of per-log rate limits).
    [[nodiscard]] Dx12PromotionTelemetry get_promotion_telemetry() const;
    /// "skip(rt={} uav={} buf={} tex={} priv_over16050={} priv_max={}) alias_fail={}" for `t`.
    static std::string format_promotion_telemetry(const Dx12PromotionTelemetry& t);

    [[nodiscard]] bool is_initialized() const {
        return initialized_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool zero_copy_section_enabled() const {
        return zero_copy_section_opt_in_;
    }
    [[nodiscard]] uint64_t vram_budget_mb() const { return vram_budget_mb_; }
    /// Real in-flight Upload Ring wraps (head wrapped to 0 before ring_tail_).
    [[nodiscard]] uint64_t upload_wrap_count() const {
        return upload_wrap_count_.load(std::memory_order_relaxed);
    }
    /// Idle Upload Ring resets (head reset to 0 after all in-flight spans completed).
    [[nodiscard]] uint64_t upload_idle_reset_count() const {
        return upload_idle_reset_count_.load(std::memory_order_relaxed);
    }
    /// Monotonic epoch incremented on BOTH real wraps and idle resets (safe for slice reuse checks).
    [[nodiscard]] uint64_t upload_ring_epoch() const {
        return upload_ring_epoch_.load(std::memory_order_relaxed);
    }
    [[nodiscard]] Dx12MemoryStats get_stats() const;

private:
    static constexpr uint64_t kOverflowChunkBytes = 8ULL * 1024ULL * 1024ULL;
    Dx12MemoryManager() = default;
    ~Dx12MemoryManager() = default;

    Dx12UploadSlice alloc_from_overflow_chunk_locked(uint64_t req_size, uint64_t req_align);

    struct InFlightSpan {
        uint64_t end_offset  = 0;
        uint64_t fence_value = 0;
    };

    struct DeferredOverflow {
        ID3D12Resource* resource    = nullptr;
        uint64_t        fence_value = 0;
    };

    struct DefaultHeapSlab {
        ID3D12Heap* heap       = nullptr;
        uint64_t    size_bytes = 0;
        uint64_t    cursor     = 0;
        D3D12_HEAP_FLAGS flags = D3D12_HEAP_FLAG_NONE;
    };

    /// Returns true if ring_head_ was reset from > 0 back to 0 (idle reset).
    bool recycle_completed_locked(uint64_t completed_fence);
    bool wait_for_fence_value(uint64_t target_value, uint32_t timeout_ms);
    ID3D12Resource* try_alloc_from_default_slab_locked(ID3D12Device10* dev,
                                                       const D3D12_RESOURCE_DESC& native_desc,
                                                       D3D12_RESOURCE_STATES initial_state,
                                                       uint64_t alloc_size,
                                                       uint64_t alloc_align,
                                                       bool allow_new_slab = true);

    mutable std::mutex mtx_;
    mutable std::mutex slab_mtx_;
    std::atomic<bool> initialized_{false};

    // Persistent Level-1 Upload Ring
    ID3D12Resource* upload_ring_        = nullptr;
    uint8_t*        upload_mapped_      = nullptr;
    uint64_t        upload_gpu_va_base_ = 0;
    uint64_t        upload_ring_size_   = 0;
    uint64_t        ring_head_          = 0;
    uint64_t        ring_tail_          = 0;
    bool            ring_dirty_         = false;

    ID3D12Resource* overflow_chunk_        = nullptr;
    uint8_t*        overflow_chunk_mapped_ = nullptr;
    uint64_t        overflow_chunk_gpu_va_ = 0;
    uint64_t        overflow_chunk_size_   = 0;
    uint64_t        overflow_chunk_cursor_ = 0;

    ID3D12Fence*    upload_fence_       = nullptr;
    HANDLE          upload_fence_event_ = nullptr;
    uint64_t        next_fence_value_   = 1;
    uint64_t        last_timed_out_fence_ = 0;
    std::deque<InFlightSpan>     in_flight_spans_;
    std::deque<DeferredOverflow> deferred_overflows_;

    // Level-2 DEFAULT 64 MiB Slab Pool
    std::vector<DefaultHeapSlab> default_slabs_;
    uint64_t vram_budget_mb_          = 7054;
    uint64_t last_budget_check_frame_ = 0;
    bool     zero_copy_section_opt_in_ = false;

    // Telemetry
    std::atomic<uint64_t> upload_alloc_count_{0};
    std::atomic<uint64_t> upload_bytes_total_{0};
    std::atomic<uint64_t> upload_unflushed_bytes_{0};
    std::atomic<uint64_t> upload_overflow_count_{0};
    std::atomic<uint64_t> upload_wrap_count_{0};
    std::atomic<uint64_t> upload_idle_reset_count_{0};
    std::atomic<uint64_t> upload_ring_epoch_{0};
    std::atomic<uint64_t> upload_fence_stalls_{0};
    std::atomic<uint64_t> guest_upload_allocs_{0};
    std::atomic<uint64_t> guest_upload_bytes_{0};
    std::atomic<uint64_t> promoted_resource_count_{0};
    std::atomic<uint64_t> promoted_vram_bytes_{0};
    std::atomic<uint64_t> eviction_runs_{0};
    std::atomic<uint64_t> evicted_resources_{0};
    std::atomic<uint64_t> evicted_bytes_{0};
    std::atomic<uint64_t> vram_last_mb_{0};
    std::atomic<uint64_t> vram_peak_mb_{0};

    // Promotion telemetry (never gated by log caps)
    std::atomic<uint64_t> skip_rt_ds_{0};
    std::atomic<uint64_t> skip_uav_{0};
    std::atomic<uint64_t> skip_buf_{0};
    std::atomic<uint64_t> skip_tex_{0};
    std::atomic<uint64_t> priv_over_uav_cap_hits_{0};
    std::atomic<uint64_t> priv_peak_seen_mb_{0};
    std::atomic<uint64_t> alias_buf_create_fails_{0};
};

} // namespace mendoza::gpu

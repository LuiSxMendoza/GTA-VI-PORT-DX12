#pragma once
// ============================================================================
//  Mendoza | GTA VI — DirectX 12 Resource & VA Aliasing Tracker (Fase M2)
//  Synchronizes guest unified memory (xmem.dll) with native ID3D12Resource,
//  provides amortized O(1) 64 KiB sharded VA lookup + interval map, tracks
//  dirty CPU/DStorage SW_4KB_S texture writes, and drives LRU VRAM eviction.
// ============================================================================

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>
#include <d3d12.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace mendoza::gpu {

struct MendozaResourceX;

enum Dx12ResStateFlags : uint32_t {
    kDx12ResFlagNone            = 0u,
    kDx12ResFlagTiledSw4kbS     = 1u << 0,
    kDx12ResFlagDirtyCpuWrite   = 1u << 1,
    kDx12ResFlagPromotedDefault = 1u << 2,
    kDx12ResFlagEvicted         = 1u << 3,
    kDx12ResFlagBuffer          = 1u << 4,
    kDx12ResFlagRenderTarget    = 1u << 5,
    kDx12ResFlagDepthStencil    = 1u << 6,
    kDx12ResFlagGpuWritten      = 1u << 7,
    kDx12ResFlagDirtyCpuSubRanges = 1u << 8,
};

struct Dx12DirtyByteRange {
    uint64_t offset = 0;
    uint64_t size   = 0;
};

struct Dx12UmaSyncPagePlan {
    uint32_t page_index = 0;
    uint64_t new_hash = 0;
    uint64_t new_nonzero_bits = 0;
    uint64_t lines_zeroed = 0;   // 64 B lines synced non-zero -> zero in this page
    std::vector<Dx12DirtyByteRange> ranges;
};

struct Dx12UmaSyncZeroCopyPage {
    uint32_t page_index = 0;
    uint64_t new_hash = 0;
    uint64_t new_nonzero_bits = 0;
};

struct UmaSyncState {
    mutable std::mutex state_mtx;
    ID3D12Resource* const expected_native = nullptr;
    const uint64_t size_bytes = 0;
    const size_t metadata_bytes = 0;
    std::vector<uint64_t> page_hashes;      // one 64-bit hash per 4 KiB page
    std::vector<uint64_t> nonzero_bits64;   // one bit per 64 B line, packed per page
    uint32_t next_scan_page = 0u;
    uint64_t last_synced_frame = UINT64_MAX;
    bool retired = false;

    UmaSyncState(ID3D12Resource* native, uint64_t sz, size_t meta_bytes,
                 size_t page_count, uint64_t zero_hash)
        : expected_native(native),
          size_bytes(sz),
          metadata_bytes(meta_bytes),
          page_hashes(page_count, zero_hash),
          nonzero_bits64(page_count, 0ULL) {}
};

struct Dx12UmaSyncPlan {
    std::shared_ptr<UmaSyncState> state;
    uint64_t base_va = 0;
    const void* cpu_ptr = nullptr;
    ID3D12Resource* native_res = nullptr; // non-owning identity; caller owns a GPU ref
    uint64_t size_bytes = 0;
    uint64_t current_frame = 0;
    uint32_t start_page = 0u;
    uint32_t stop_page = 0u;
    uint64_t pages_scanned = 0;
    uint64_t pages_dirty = 0;
    uint64_t lines_copied = 0;
    uint64_t lines_zeroed = 0;
    uint64_t bytes_copied = 0;
    uint64_t packed_bytes = 0;
    uint64_t scan_us = 0;
    bool scan_complete = false;
    bool reached_end = false;
    bool skipped_dedup = false;
    bool is_targeted = false;
    uint64_t dirty_subranges_gen = 0;
    std::vector<Dx12UmaSyncPagePlan> pages;
    std::vector<Dx12UmaSyncZeroCopyPage> hash_only_pages;
};

/// Cumulative UMA sync telemetry (process-wide atomics, never gated by log caps).
struct Dx12UmaTelemetry {
    uint64_t scans = 0;      // real scans executed (dedup skips excluded)
    uint64_t scan_us = 0;    // accumulated prepare_uma_sync_plan() scan time
    uint64_t exec_us = 0;    // accumulated slice packing + CopyBufferRegion emission time
    uint64_t bytes = 0;      // CPU->GPU bytes actually copied (committed prefix only)
    uint64_t ops = 0;        // CopyBufferRegion ops emitted after multi-page coalescing
    uint64_t zeroed = 0;     // 64 B lines synced non-zero -> zero (committed prefix only)
    uint64_t no_slice = 0;   // plans rolled back for lack of a non-overflow Upload Ring slice
    uint64_t meta_cap = 0;   // METADATA_CAP_HIT events
};

struct Dx12ResolvedResource {
    MendozaResourceX*     guest_res     = nullptr;
    ID3D12Resource*       native_res    = nullptr; // Non-owning snapshot; use acquire_native_resource() for GPU use
    uint64_t              base_va       = 0;
    uint64_t              offset        = 0;
    uint64_t              size_bytes    = 0;
    uint32_t              state_flags        = 0;
    uint32_t              last_cpu_row_pitch = 0;
    D3D12_RESOURCE_STATES current_state      = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_DESC   desc{};
};

struct Dx12ResourceTrackerStats {
    uint64_t registered_resources     = 0;
    uint64_t active_resources         = 0;
    uint64_t promoted_native_count    = 0;
    uint64_t promoted_vram_bytes      = 0;
    uint64_t va_lookups               = 0;
    uint64_t va_shard_hits            = 0;
    uint64_t va_map_hits              = 0;
    uint64_t dirty_cpu_writes         = 0;
    uint64_t dirty_tiled_sw4kbs_count = 0;
    uint64_t unmap_barriers           = 0;
    uint64_t sync_evictions           = 0;
    uint64_t deferred_frees_queued    = 0;
    uint64_t deferred_frees_reclaimed = 0;
    uint64_t lru_evictions            = 0;
};

class Dx12ResourceTracker {
public:
    static Dx12ResourceTracker& instance();

    bool initialize();
    void shutdown();

    /// Advance frame watermark, retire deferred native releases and host VirtualFree entries.
    void on_frame_begin(uint64_t frame_id);

    /// Register / unregister a guest MendozaResourceX wrapper in the VA index.
    void register_resource(MendozaResourceX* res);
    void unregister_resource(MendozaResourceX* res);

    /// Register an untracked guest texture discovered via DeviceSlot70 (e.g. RAGE UI/streaming
    /// textures placed directly in unified memory without CreatePlacedResource).
    /// Replaces an existing untracked non-RT/DS entry at base_va if allow_replace is true.
    bool register_untracked_texture(uint64_t base_va,
                                    const D3D12_RESOURCE_DESC& desc,
                                    uint64_t size_bytes,
                                    bool allow_replace = false);

    /// Amortized O(1) resolution of any 48-bit guest GPU VA via 64 KiB sharded index
    /// with ordered interval-map fallback under shared_mutex.
    bool resolve_va(uint64_t gpu_va, Dx12ResolvedResource& out);

    /// Acquire (AddRef'd) native DEFAULT ID3D12Resource for `base_va`, lazily
    /// promoting it via Dx12MemoryManager if not yet in VRAM and not under unmap.
    /// Caller MUST call Release() on the returned pointer if non-null.
    ID3D12Resource* acquire_native_resource(uint64_t base_va,
                                            D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_COMMON,
                                            bool allow_promote = true);

    /// Lightweight LRU touch for persistent descriptors already bound without acquire_native_resource().
    void touch_va_lru(uint64_t gpu_va);

    /// Track logical D3D12 resource state transitions for barriers & clears.
    void set_resource_state(uint64_t base_va, D3D12_RESOURCE_STATES new_state);
    [[nodiscard]] D3D12_RESOURCE_STATES get_resource_state(uint64_t base_va) const;

    /// Clear dirty flag after GPU upload / SW_4KB_S detile completes.
    void clear_dirty_flag(uint64_t base_va);

    /// Mark a promoted resource as written by the GPU (e.g. bound as UAV) so CPU->GPU
    /// dirty_bufs sync will not overwrite GPU-produced contents with stale host RAM.
    void mark_gpu_written(uint64_t base_va);

    /// Snapshot pending dirty SW_4KB_S textures for GPU detiling (returns up to max_count base VAs).
    size_t collect_dirty_tiled_vas(std::vector<uint64_t>& out_vas, size_t max_count = 16);

    /// Snapshot pending dirty promoted resources (buffers or textures, excluding RT/DS)
    /// needing CPU -> GPU synchronization.
    size_t collect_dirty_promoted_vas(std::vector<uint64_t>& out_vas, bool want_buffers, size_t max_count = 16);

    /// Drain coalesced CPU-written sub-ranges queued on a GPU-written UAV buffer.
    size_t take_dirty_cpu_ranges(uint64_t base_va, std::vector<Dx12DirtyByteRange>& out_ranges);

    /// Re-queue coalesced CPU-written sub-ranges that could not fit in the current frame budget.
    void restore_dirty_cpu_ranges(uint64_t base_va, const std::vector<Dx12DirtyByteRange>& ranges);

    /// Collect promoted CPU-backed UAV buffers eligible for incremental UMA synchronization.
    size_t collect_uma_sync_vas(std::vector<uint64_t>& out_vas, size_t max_count = 8);

    /// Build a bounded 4 KiB page / 64 B line CPU->GPU upload plan outside map_mtx_.
    /// Mutates no persistent UMA sync state; caller commits completed prefix via commit_uma_sync_plan().
    bool prepare_uma_sync_plan(uint64_t base_va, ID3D12Resource* expected_native,
                               uint64_t current_frame, uint64_t max_copy_bytes,
                               size_t max_ranges, Dx12UmaSyncPlan& out_plan);
    /// Transactionally commit the contiguous emitted prefix of `plan.pages`.
    /// Returns the resulting `next_scan_page` cursor.
    uint32_t commit_uma_sync_plan(const Dx12UmaSyncPlan& plan,
                                  uint32_t completed_prefix_count,
                                  bool stopped_early,
                                  uint32_t first_unemitted_page);

    /// Cumulative UMA sync telemetry (atomics; independent of per-log rate limits).
    [[nodiscard]] Dx12UmaTelemetry get_uma_telemetry() const;
    /// Report one emitted UMA sync (committed prefix): packing/emission time, bytes, ops, zeroed lines.
    void note_uma_exec(uint64_t exec_us, uint64_t bytes, uint64_t ops, uint64_t lines_zeroed);
    /// Report one UMA sync plan rolled back for lack of an Upload Ring slice.
    void note_uma_no_slice();
    /// "uma(sc={} ms={:.1f} mb={:.1f} ops={} z={} nosl={} mcap={})" for `t`.
    static std::string format_uma_telemetry(const Dx12UmaTelemetry& t);
    /// Window delta (current - io_prev) formatted by format_uma_telemetry(); io_prev is refreshed.
    [[nodiscard]] std::string format_uma_telemetry_since(Dx12UmaTelemetry& io_prev) const;

    /// Called by memory_emulation.cpp around placeholder/view unmaps to prevent
    /// concurrent GPU import/read races on reclaimed unified memory ranges.
    void begin_host_unmap(uint64_t va, uint64_t size_bytes);
    void end_host_unmap(uint64_t va, uint64_t size_bytes);

    /// Synchronously evict GPU resources referencing [va, va + size_bytes).
    void evict_host_imported_buffers_sync(uint64_t va, uint64_t size_bytes);

    /// Defer host VirtualFree until in-flight GPU frames finish referencing ptr.
    /// Returns true if deferred (caller must NOT free immediately).
    bool defer_host_virtual_free(void* ptr, size_t size_bytes, uint64_t current_frame);

    /// Called by xg_xs.dll CopyIntoSubresource when CPU updates texture bytes.
    void notify_subresource_cpu_write(uint64_t base_va, uint32_t row_pitch_bytes);

    /// Called by DStorage / BCPack / CopyMemoryToMemory when bytes are written to a VA range.
    void notify_range_cpu_write(uint64_t va, uint64_t size_bytes, bool hint_sw4kbs = false,
                                bool clear_sw4kbs = false, uint32_t row_pitch_bytes = 0u);

    /// Called by Dx12MemoryManager when local VRAM > 85% budget: releases native
    /// DEFAULT copies of cold resources (> min_age_frames) while keeping guest memory.
    uint64_t evict_cold_resources_lru(uint64_t current_frame,
                                      uint64_t min_age_frames,
                                      uint64_t target_reclaim_bytes,
                                      uint64_t* out_evicted_count = nullptr);

    [[nodiscard]] uint64_t latest_frame() const {
        return latest_frame_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] uint64_t promoted_vram_bytes() const noexcept {
        return promoted_vram_bytes_.load(std::memory_order_relaxed);
    }

    [[nodiscard]] Dx12ResourceTrackerStats get_stats() const;

    struct MemoryBreakdownSnapshot {
        uint64_t deferred_native_count   = 0;
        uint64_t deferred_native_bytes   = 0;
        uint64_t deferred_free_count     = 0;
        uint64_t deferred_free_bytes     = 0;
        uint64_t uma_sync_metadata_bytes = 0;
    };
    [[nodiscard]] MemoryBreakdownSnapshot get_memory_breakdown_snapshot() const noexcept;

    void enqueue_deferred_native_release(ID3D12Resource* res, uint64_t frame, uint64_t size_bytes = 0ULL);
    void drain_retired_deferred(uint64_t frame_id);

private:
    Dx12ResourceTracker() = default;
    ~Dx12ResourceTracker() = default;

    static constexpr size_t   kShardCount        = 64;
    static constexpr uint64_t kPageShift         = 16; // 64 KiB
    static constexpr uint64_t kMaxIndexedPages   = 4096; // 256 MiB direct page index cap per resource

    struct TrackedEntry {
        uint64_t              base_va            = 0;
        uint64_t              size_bytes         = 0;
        MendozaResourceX*     guest_res          = nullptr;
        ID3D12Resource*       native_res         = nullptr;
        uint64_t              native_vram_bytes  = 0;
        D3D12_RESOURCE_DESC   desc{};
        D3D12_HEAP_TYPE       heap_type          = D3D12_HEAP_TYPE_DEFAULT;
        D3D12_RESOURCE_STATES current_state      = D3D12_RESOURCE_STATE_COMMON;
        uint32_t              state_flags        = kDx12ResFlagNone;
        uint32_t              last_cpu_row_pitch = 0;
        uint64_t              last_used_frame    = 0;
        std::vector<Dx12DirtyByteRange> dirty_cpu_ranges;
        uint64_t                        dirty_subranges_gen = 0;
        bool                            dirty_subranges_overflow = false;
        std::shared_ptr<UmaSyncState>   uma_state;
    };

    struct PageShard {
        std::unordered_map<uint64_t, uint64_t> page_to_base_va;
    };

    struct UnmapRange {
        uint64_t start = 0;
        uint64_t end   = 0;
    };

    struct DeferredHostFree {
        void*    ptr          = nullptr;
        size_t   size_bytes   = 0;
        uint64_t retire_frame = 0;
        uint64_t retire_fence = 0;
    };

    struct DeferredNativeRelease {
        ID3D12Resource* resource     = nullptr;
        uint64_t        size_bytes   = 0;
        uint64_t        retire_frame = 0;
        uint64_t        retire_fence = 0;
    };

    static size_t shard_for_page(uint64_t page_idx) {
        return static_cast<size_t>((page_idx ^ (page_idx >> 6)) & (kShardCount - 1));
    }

    void index_pages_locked(uint64_t base_va, uint64_t size_bytes);
    void unindex_pages_locked(uint64_t base_va, uint64_t size_bytes);
    void sync_dirty_sets_locked(uint64_t va, const TrackedEntry& e);
    void erase_from_dirty_sets_locked(uint64_t va);
    bool overlaps_active_unmap_locked(uint64_t start, uint64_t end) const;
    std::shared_ptr<UmaSyncState> detach_uma_sync_state_locked(TrackedEntry& entry);
    void retire_uma_sync_state(std::shared_ptr<UmaSyncState> state);
    std::shared_ptr<UmaSyncState> ensure_uma_sync_state_locked(
        TrackedEntry& entry, ID3D12Resource* expected_native,
        std::shared_ptr<UmaSyncState>& out_retired);

    mutable std::shared_mutex map_mtx_;
    std::map<uint64_t, TrackedEntry> by_va_;
    std::array<PageShard, kShardCount> shards_;
    std::unordered_set<uint64_t> dirty_promoted_vas_;
    std::unordered_set<uint64_t> dirty_tiled_vas_;
    std::atomic<size_t> uma_sync_metadata_bytes_{0};
    std::atomic<uint32_t> dirty_promoted_count_{0};
    std::atomic<uint32_t> dirty_tiled_count_{0};

    mutable std::mutex unmap_mtx_;
    std::vector<UnmapRange> active_unmaps_;

    struct DeferredUniqueInfo {
        uint64_t size_bytes = 0;
        uint32_t ref_count  = 0;
    };

    std::mutex defer_mtx_;
    std::deque<DeferredHostFree> deferred_frees_;
    std::deque<DeferredNativeRelease> deferred_native_releases_;
    std::unordered_map<ID3D12Resource*, DeferredUniqueInfo> deferred_native_unique_;
    size_t deferred_free_bytes_ = 0;
    uint64_t deferred_native_bytes_ = 0;
    std::atomic<uint64_t> deferred_native_count_atomic_{0};
    std::atomic<uint64_t> deferred_native_bytes_atomic_{0};
    std::atomic<uint64_t> deferred_free_count_atomic_{0};
    std::atomic<uint64_t> deferred_free_bytes_atomic_{0};

    std::atomic<bool>     initialized_{false};
    std::atomic<uint64_t> latest_frame_{0};
    std::atomic<uint64_t> registered_total_{0};
    std::atomic<uint64_t> promoted_native_count_{0};
    std::atomic<uint64_t> promoted_vram_bytes_{0};
    std::atomic<uint64_t> va_lookups_{0};
    std::atomic<uint64_t> va_shard_hits_{0};
    std::atomic<uint64_t> va_map_hits_{0};
    std::atomic<uint64_t> dirty_cpu_writes_{0};
    std::atomic<uint64_t> dirty_tiled_sw4kbs_{0};
    std::atomic<uint64_t> unmap_barriers_{0};
    std::atomic<uint64_t> sync_evictions_{0};
    std::atomic<uint64_t> deferred_frees_queued_{0};
    std::atomic<uint64_t> deferred_frees_reclaimed_{0};
    std::atomic<uint64_t> lru_evictions_{0};

    // Cumulative UMA sync telemetry (never gated by log caps)
    std::atomic<uint64_t> uma_scans_{0};
    std::atomic<uint64_t> uma_scan_us_{0};
    std::atomic<uint64_t> uma_exec_us_{0};
    std::atomic<uint64_t> uma_bytes_{0};
    std::atomic<uint64_t> uma_ops_{0};
    std::atomic<uint64_t> uma_zeroed_{0};
    std::atomic<uint64_t> uma_no_slice_{0};
    std::atomic<uint64_t> uma_meta_cap_{0};
};

} // namespace mendoza::gpu

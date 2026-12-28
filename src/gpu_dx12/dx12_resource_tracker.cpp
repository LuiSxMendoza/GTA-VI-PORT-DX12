// ============================================================================
//  Mendoza | GTA VI — DirectX 12 Resource & VA Aliasing Tracker (Fase M2)
// ============================================================================

#include "dx12_resource_tracker.h"

#include "dx12_com_wrappers.h"
#include "../os_vfs/memory_emulation.h"
#include "dx12_cmdlist_draw.h"
#include "dx12_context.h"
#include "dx12_memory.h"
#include "dx12_slot70.h"
#include "../diagnostics/veh_handler.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace mendoza::gpu {

namespace {

constexpr uint64_t kDeferredRetireLatencyFrames = 6ULL;
constexpr size_t   kMaxDeferredHostFreeBytes    = 128ULL * 1024ULL * 1024ULL; // protect 24 GB host RAM
constexpr uint64_t kUmaPageBytes                = 4096ULL;
constexpr uint64_t kUmaLineBytes                = 64ULL;
constexpr size_t   kMaxUmaMetadataBytes         = 8ULL * 1024ULL * 1024ULL;
constexpr size_t   kMaxUmaRangesPerPlan         = 256u;
constexpr uint64_t kMaxUmaPlanCopyBytes         = 4ULL * 1024ULL * 1024ULL;

uint64_t hash_uma_page(const uint8_t bytes[kUmaPageBytes]) {
    constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
    constexpr uint64_t kFnvPrime  = 1099511628211ULL;
    uint64_t h = kFnvOffset;
    for (size_t i = 0; i + 8u <= kUmaPageBytes; i += 8u) {
        uint64_t q = 0;
        std::memcpy(&q, bytes + i, sizeof(q));
        h ^= q;
        h *= kFnvPrime;
    }
    return h;
}

uint64_t zero_uma_page_hash() {
    static const uint64_t h = [] {
        alignas(16) uint8_t zero[kUmaPageBytes]{};
        return hash_uma_page(zero);
    }();
    return h;
}

bool uma_protection_readable(DWORD protect) noexcept {
    if ((protect & PAGE_GUARD) != 0u || (protect & PAGE_NOACCESS) != 0u) return false;
    const DWORD base = protect & 0xFFu;
    return base == PAGE_READONLY || base == PAGE_READWRITE || base == PAGE_WRITECOPY ||
           base == PAGE_EXECUTE_READ || base == PAGE_EXECUTE_READWRITE ||
           base == PAGE_EXECUTE_WRITECOPY;
}

static int seh_uma_fault_filter(unsigned long code) noexcept {
    return (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR)
        ? EXCEPTION_EXECUTE_HANDLER
        : EXCEPTION_CONTINUE_SEARCH;
}

bool seh_copy_uma_region(void* dst, const void* src, size_t bytes) noexcept {
    mendoza::diagnostics::VehHandler::enter_seh_guard();
    bool ok = false;
    __try {
        std::memcpy(dst, src, bytes);
        ok = true;
    } __except (seh_uma_fault_filter(GetExceptionCode())) {
        ok = false;
    }
    mendoza::diagnostics::VehHandler::leave_seh_guard();
    return ok;
}

bool seh_hash_uma_page_u64(const void* page_ptr,
                           uint64_t& out_hash,
                           uint64_t& out_nonzero_mask) noexcept {
    constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
    constexpr uint64_t kFnvPrime  = 1099511628211ULL;
    mendoza::diagnostics::VehHandler::enter_seh_guard();
    bool ok = false;
    __try {
        const uint8_t* bytes = static_cast<const uint8_t*>(page_ptr);
        uint64_t h = kFnvOffset;
        uint64_t nz_mask = 0ULL;
        for (size_t line = 0; line < 64u; ++line) {
            const uint8_t* lp = bytes + line * 64u;
            uint64_t line_or = 0ULL;
            for (size_t k = 0; k < 8u; ++k) {
                uint64_t q = 0ULL;
                std::memcpy(&q, lp + k * 8u, sizeof(q));
                line_or |= q;
                h ^= q;
                h *= kFnvPrime;
            }
            if (line_or != 0ULL) nz_mask |= (1ULL << line);
        }
        out_hash = h;
        out_nonzero_mask = nz_mask;
        ok = true;
    } __except (seh_uma_fault_filter(GetExceptionCode())) {
        ok = false;
    }
    mendoza::diagnostics::VehHandler::leave_seh_guard();
    return ok;
}

void hash_uma_buffer_u64(const uint8_t bytes[kUmaPageBytes],
                         size_t valid_bytes,
                         uint64_t& out_hash,
                         uint64_t& out_nonzero_mask) noexcept {
    constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
    constexpr uint64_t kFnvPrime  = 1099511628211ULL;
    uint64_t h = kFnvOffset;
    uint64_t nz_mask = 0ULL;
    for (size_t line = 0; line < 64u; ++line) {
        const size_t line_off = line * 64u;
        const uint8_t* lp = bytes + line_off;
        uint64_t line_or = 0ULL;
        for (size_t k = 0; k < 8u; ++k) {
            uint64_t q = 0ULL;
            std::memcpy(&q, lp + k * 8u, sizeof(q));
            line_or |= q;
            h ^= q;
            h *= kFnvPrime;
        }
        if (line_off < valid_bytes && line_or != 0ULL) {
            nz_mask |= (1ULL << line);
        }
    }
    out_hash = h;
    out_nonzero_mask = nz_mask;
}

bool is_scarlett_tiled_layout(D3D12_TEXTURE_LAYOUT layout) {
    const uint32_t raw = static_cast<uint32_t>(layout);
    // In Scarlett D3D12.X, Layout == 0x100u is LINEAR (256B-aligned row pitch), not tiled.
    return raw > 0x100u || layout == D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE;
}

bool ranges_overlap(uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end) {
    return a_start < b_end && b_start < a_end;
}

} // namespace

std::shared_ptr<UmaSyncState> Dx12ResourceTracker::detach_uma_sync_state_locked(TrackedEntry& entry) {
    return std::move(entry.uma_state);
}

void Dx12ResourceTracker::retire_uma_sync_state(std::shared_ptr<UmaSyncState> state) {
    if (!state) return;
    size_t refund = 0u;
    {
        std::lock_guard slk(state->state_mtx);
        if (!state->retired) {
            state->retired = true;
            refund = state->metadata_bytes;
        }
    }
    if (refund > 0u) {
        size_t cur = uma_sync_metadata_bytes_.load(std::memory_order_relaxed);
        while (true) {
            const size_t next = (refund <= cur) ? (cur - refund) : 0u;
            if (uma_sync_metadata_bytes_.compare_exchange_weak(
                    cur, next, std::memory_order_acq_rel, std::memory_order_relaxed)) {
                break;
            }
        }
    }
}

std::shared_ptr<UmaSyncState> Dx12ResourceTracker::ensure_uma_sync_state_locked(
    TrackedEntry& entry,
    ID3D12Resource* expected_native,
    std::shared_ptr<UmaSyncState>& out_retired) {
    if (!expected_native || entry.native_res != expected_native) return nullptr;
    const uint64_t page_count64 = (entry.size_bytes + kUmaPageBytes - 1ULL) / kUmaPageBytes;
    if (page_count64 == 0ULL || page_count64 > static_cast<uint64_t>(SIZE_MAX)) return nullptr;
    const size_t page_count = static_cast<size_t>(page_count64);
    if (entry.uma_state &&
        entry.uma_state->expected_native == expected_native &&
        entry.uma_state->page_hashes.size() == page_count &&
        entry.uma_state->nonzero_bits64.size() == page_count) {
        return entry.uma_state;
    }

    if (entry.uma_state) {
        out_retired = std::move(entry.uma_state);
    }

    const size_t needed = page_count * 2u * sizeof(uint64_t);
    const size_t retired_credit = out_retired ? out_retired->metadata_bytes : 0u;
    size_t cur = uma_sync_metadata_bytes_.load(std::memory_order_relaxed);
    bool reserved = false;
    while (true) {
        const size_t effective = (retired_credit <= cur) ? (cur - retired_credit) : 0u;
        if (needed > kMaxUmaMetadataBytes || effective > kMaxUmaMetadataBytes - needed) {
            break;
        }
        if (uma_sync_metadata_bytes_.compare_exchange_weak(
                cur, cur + needed, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            reserved = true;
            break;
        }
    }
    if (!reserved) {
        // Cumulative telemetry: counted on EVERY cap hit, never gated by the 16-log cap below.
        uma_meta_cap_.fetch_add(1u, std::memory_order_relaxed);
        static std::atomic<uint32_t> s_meta_cap_logs{0};
        if (s_meta_cap_logs.fetch_add(1u, std::memory_order_relaxed) < 16u) {
            spdlog::warn("[Dx12UmaSync] METADATA_CAP_HIT va=0x{:X} needed={} used={} cap={}",
                         static_cast<unsigned long long>(entry.base_va),
                         needed, cur, kMaxUmaMetadataBytes);
        }
        return nullptr;
    }

    auto state = std::make_shared<UmaSyncState>(
        expected_native, entry.size_bytes, needed, page_count, zero_uma_page_hash());
    entry.uma_state = state;
    return state;
}

Dx12ResourceTracker& Dx12ResourceTracker::instance() {
    static Dx12ResourceTracker inst;
    return inst;
}

bool Dx12ResourceTracker::initialize() {
    if (initialized_.exchange(true, std::memory_order_acq_rel)) {
        return true;
    }
    latest_frame_.store(0, std::memory_order_relaxed);
    spdlog::info("[Dx12ResourceTracker] Initialized (64-shard 64 KiB VA index + interval map)");
    return true;
}

void Dx12ResourceTracker::shutdown() {
    if (!initialized_.exchange(false, std::memory_order_acq_rel)) return;

    Dx12ContextManager::instance().wait_for_gpu_idle();

    std::vector<ID3D12Resource*> to_release;
    std::vector<std::shared_ptr<UmaSyncState>> retired_uma;
    {
        std::unique_lock lk(map_mtx_);
        for (auto& [va, entry] : by_va_) {
            (void)va;
            if (auto st = detach_uma_sync_state_locked(entry)) {
                retired_uma.push_back(std::move(st));
            }
            if (entry.native_res) {
                to_release.push_back(entry.native_res);
                entry.native_res = nullptr;
            }
        }
        by_va_.clear();
        dirty_promoted_vas_.clear();
        dirty_tiled_vas_.clear();
        dirty_promoted_count_.store(0u, std::memory_order_release);
        dirty_tiled_count_.store(0u, std::memory_order_release);
        for (auto& s : shards_) {
            s.page_to_base_va.clear();
        }
    }
    for (auto& st : retired_uma) {
        retire_uma_sync_state(std::move(st));
    }

    for (ID3D12Resource* r : to_release) {
        if (r) r->Release();
    }

    {
        std::lock_guard lk(defer_mtx_);
        for (auto& item : deferred_native_releases_) {
            if (item.resource) item.resource->Release();
        }
        deferred_native_releases_.clear();
        deferred_native_unique_.clear();
        deferred_native_bytes_ = 0;
        deferred_native_count_atomic_.store(0, std::memory_order_relaxed);
        deferred_native_bytes_atomic_.store(0, std::memory_order_relaxed);

        for (auto& df : deferred_frees_) {
            if (df.ptr) {
                VirtualFree(df.ptr, 0, MEM_RELEASE);
                deferred_frees_reclaimed_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        deferred_frees_.clear();
        deferred_free_bytes_ = 0;
        deferred_free_count_atomic_.store(0, std::memory_order_relaxed);
        deferred_free_bytes_atomic_.store(0, std::memory_order_relaxed);
    }

    {
        std::lock_guard lk(unmap_mtx_);
        active_unmaps_.clear();
    }

    promoted_native_count_.store(0, std::memory_order_relaxed);
    promoted_vram_bytes_.store(0, std::memory_order_relaxed);

    spdlog::info("[Dx12ResourceTracker] Shutdown (registered={}, lookups={}, shard_hits={}, dirty_cpu={}, unmaps={}, lru_evict={})",
                 registered_total_.load(std::memory_order_relaxed),
                 va_lookups_.load(std::memory_order_relaxed),
                 va_shard_hits_.load(std::memory_order_relaxed),
                 dirty_cpu_writes_.load(std::memory_order_relaxed),
                 unmap_barriers_.load(std::memory_order_relaxed),
                 lru_evictions_.load(std::memory_order_relaxed));
}

void Dx12ResourceTracker::on_frame_begin(uint64_t frame_id) {
    latest_frame_.store(frame_id, std::memory_order_relaxed);
    drain_retired_deferred(frame_id);
}

void Dx12ResourceTracker::drain_retired_deferred(uint64_t frame_id) {
    if (!initialized_.load(std::memory_order_acquire)) return;

    const uint64_t completed_fence = Dx12CommandExecutor::instance().completed_gpu_fence();
    const bool gpu_lost = (Dx12ContextManager::instance().device_lost_count() > 0u ||
                           completed_fence == UINT64_MAX);

    std::vector<ID3D12Resource*> release_now;
    std::vector<void*> free_now;
    if (!gpu_lost) {
        std::lock_guard lk(defer_mtx_);
        size_t write_idx = 0;
        for (size_t i = 0; i < deferred_native_releases_.size(); ++i) {
            const DeferredNativeRelease item = deferred_native_releases_[i];
            const bool ready = (item.retire_fence != 0ULL)
                ? (frame_id >= item.retire_frame && completed_fence >= item.retire_fence)
                : (frame_id >= item.retire_frame);
            if (ready) {
                release_now.push_back(item.resource);
                auto uit = deferred_native_unique_.find(item.resource);
                if (uit != deferred_native_unique_.end()) {
                    if (uit->second.ref_count <= 1u) {
                        const uint64_t uniq_sz = uit->second.size_bytes;
                        deferred_native_bytes_ = (deferred_native_bytes_ >= uniq_sz)
                            ? (deferred_native_bytes_ - uniq_sz) : 0ULL;
                        deferred_native_unique_.erase(uit);
                    } else {
                        --uit->second.ref_count;
                    }
                }
            } else {
                if (write_idx != i) {
                    deferred_native_releases_[write_idx] = item;
                }
                ++write_idx;
            }
        }
        deferred_native_releases_.resize(write_idx);
        deferred_native_count_atomic_.store(deferred_native_releases_.size(), std::memory_order_relaxed);
        deferred_native_bytes_atomic_.store(deferred_native_bytes_, std::memory_order_relaxed);

        size_t free_write_idx = 0;
        for (size_t i = 0; i < deferred_frees_.size(); ++i) {
            const DeferredHostFree item = deferred_frees_[i];
            const bool ready = (item.retire_fence != 0ULL)
                ? (frame_id >= item.retire_frame && completed_fence >= item.retire_fence)
                : (frame_id >= item.retire_frame);
            if (ready) {
                free_now.push_back(item.ptr);
                deferred_free_bytes_ = (deferred_free_bytes_ >= item.size_bytes)
                    ? (deferred_free_bytes_ - item.size_bytes) : 0ULL;
            } else {
                if (free_write_idx != i) {
                    deferred_frees_[free_write_idx] = item;
                }
                ++free_write_idx;
            }
        }
        deferred_frees_.resize(free_write_idx);
        deferred_free_count_atomic_.store(deferred_frees_.size(), std::memory_order_relaxed);
        deferred_free_bytes_atomic_.store(deferred_free_bytes_, std::memory_order_relaxed);
    }

    for (ID3D12Resource* r : release_now) {
        if (r) r->Release();
    }
    if (!free_now.empty()) {
        for (void* p : free_now) {
            if (p) {
                VirtualFree(p, 0, MEM_RELEASE);
                deferred_frees_reclaimed_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        com_invalidate_mem_probe_cache();
    }
}

void Dx12ResourceTracker::index_pages_locked(uint64_t base_va, uint64_t size_bytes) {
    if (base_va == 0 || size_bytes == 0) return;
    const uint64_t first_page = base_va >> kPageShift;
    const uint64_t last_page  = (base_va + size_bytes - 1ULL) >> kPageShift;
    const uint64_t count      = (std::min<uint64_t>)(last_page - first_page + 1ULL, kMaxIndexedPages);
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t p = first_page + i;
        shards_[shard_for_page(p)].page_to_base_va[p] = base_va;
    }
}

void Dx12ResourceTracker::unindex_pages_locked(uint64_t base_va, uint64_t size_bytes) {
    if (base_va == 0 || size_bytes == 0) return;
    const uint64_t first_page = base_va >> kPageShift;
    const uint64_t last_page  = (base_va + size_bytes - 1ULL) >> kPageShift;
    const uint64_t count      = (std::min<uint64_t>)(last_page - first_page + 1ULL, kMaxIndexedPages);
    for (uint64_t i = 0; i < count; ++i) {
        const uint64_t p = first_page + i;
        auto& tbl = shards_[shard_for_page(p)].page_to_base_va;
        auto it = tbl.find(p);
        if (it != tbl.end() && it->second == base_va) {
            tbl.erase(it);
        }
    }
}

void Dx12ResourceTracker::sync_dirty_sets_locked(uint64_t va, const TrackedEntry& e) {
    const bool is_dirty_promoted =
        (e.native_res != nullptr) &&
        ((e.state_flags & (kDx12ResFlagDirtyCpuWrite | kDx12ResFlagDirtyCpuSubRanges)) != 0u) &&
        ((e.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil)) == 0u);
    if (is_dirty_promoted) {
        dirty_promoted_vas_.insert(va);
    } else {
        dirty_promoted_vas_.erase(va);
    }

    const bool is_dirty_tiled =
        ((e.state_flags & (kDx12ResFlagTiledSw4kbS | kDx12ResFlagDirtyCpuWrite)) ==
         (kDx12ResFlagTiledSw4kbS | kDx12ResFlagDirtyCpuWrite));
    if (is_dirty_tiled) {
        dirty_tiled_vas_.insert(va);
    } else {
        dirty_tiled_vas_.erase(va);
    }

    dirty_promoted_count_.store(static_cast<uint32_t>(dirty_promoted_vas_.size()), std::memory_order_release);
    dirty_tiled_count_.store(static_cast<uint32_t>(dirty_tiled_vas_.size()), std::memory_order_release);
}

void Dx12ResourceTracker::erase_from_dirty_sets_locked(uint64_t va) {
    dirty_promoted_vas_.erase(va);
    dirty_tiled_vas_.erase(va);
    dirty_promoted_count_.store(static_cast<uint32_t>(dirty_promoted_vas_.size()), std::memory_order_release);
    dirty_tiled_count_.store(static_cast<uint32_t>(dirty_tiled_vas_.size()), std::memory_order_release);
}

bool Dx12ResourceTracker::overlaps_active_unmap_locked(uint64_t start, uint64_t end) const {
    for (const auto& r : active_unmaps_) {
        if (ranges_overlap(start, end, r.start, r.end)) {
            return true;
        }
    }
    return false;
}

Dx12ResourceTracker::MemoryBreakdownSnapshot Dx12ResourceTracker::get_memory_breakdown_snapshot() const noexcept {
    MemoryBreakdownSnapshot snap{};
    snap.deferred_native_count   = deferred_native_count_atomic_.load(std::memory_order_relaxed);
    snap.deferred_native_bytes   = deferred_native_bytes_atomic_.load(std::memory_order_relaxed);
    snap.deferred_free_count     = deferred_free_count_atomic_.load(std::memory_order_relaxed);
    snap.deferred_free_bytes     = deferred_free_bytes_atomic_.load(std::memory_order_relaxed);
    snap.uma_sync_metadata_bytes = static_cast<uint64_t>(uma_sync_metadata_bytes_.load(std::memory_order_relaxed));
    return snap;
}

void Dx12ResourceTracker::enqueue_deferred_native_release(ID3D12Resource* res, uint64_t frame, uint64_t size_bytes) {
    if (!res) return;
    if (!initialized_.load(std::memory_order_acquire)) {
        res->Release();
        return;
    }
    const uint64_t cur_frame = (frame != 0ULL) ? frame : latest_frame_.load(std::memory_order_relaxed);
    const uint64_t sub_fence = Dx12CommandExecutor::instance().pending_or_next_gpu_fence();
    const uint64_t retire_frame = (sub_fence > 0ULL) ? (cur_frame + 1ULL) : (cur_frame + kDeferredRetireLatencyFrames);
    {
        std::lock_guard lk(defer_mtx_);
        auto uit = deferred_native_unique_.find(res);
        if (uit != deferred_native_unique_.end()) {
            ++uit->second.ref_count;
            deferred_native_releases_.push_back({res, uit->second.size_bytes, retire_frame, sub_fence});
            deferred_native_count_atomic_.store(deferred_native_releases_.size(), std::memory_order_relaxed);
            return;
        }
    }
    if (size_bytes == 0ULL) {
        const D3D12_RESOURCE_DESC rdesc = res->GetDesc();
        if (rdesc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
            size_bytes = rdesc.Width;
        } else if (auto* dev = Dx12ContextManager::instance().ctx().device) {
            const D3D12_RESOURCE_ALLOCATION_INFO ai = dev->GetResourceAllocationInfo(0, 1, &rdesc);
            if (ai.SizeInBytes != UINT64_MAX) {
                size_bytes = ai.SizeInBytes;
            }
        }
    }
    std::lock_guard lk(defer_mtx_);
    auto [uit, inserted] = deferred_native_unique_.emplace(res, DeferredUniqueInfo{size_bytes, 1u});
    if (inserted) {
        deferred_native_bytes_ += size_bytes;
    } else {
        ++uit->second.ref_count;
        size_bytes = uit->second.size_bytes;
    }
    deferred_native_releases_.push_back({res, size_bytes, retire_frame, sub_fence});
    deferred_native_count_atomic_.store(deferred_native_releases_.size(), std::memory_order_relaxed);
    deferred_native_bytes_atomic_.store(deferred_native_bytes_, std::memory_order_relaxed);
}

void Dx12ResourceTracker::register_resource(MendozaResourceX* res) {
    if (!res || res->gpu_va == 0 || res->size_bytes == 0) return;
    if (!initialized_.load(std::memory_order_acquire)) return;

    TrackedEntry entry{};
    entry.base_va = res->gpu_va;
    entry.size_bytes = res->size_bytes;
    entry.guest_res = res;
    entry.desc = res->desc;
    entry.heap_type = res->heap_type;
    entry.current_state = D3D12_RESOURCE_STATE_COMMON;
    entry.last_used_frame = latest_frame_.load(std::memory_order_relaxed);

    uint32_t flags = kDx12ResFlagNone;
    if (res->desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
        flags |= kDx12ResFlagBuffer;
    } else if (is_scarlett_tiled_layout(res->desc.Layout)) {
        flags |= kDx12ResFlagTiledSw4kbS;
    }
    if (res->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET) {
        flags |= kDx12ResFlagRenderTarget;
    }
    if (res->desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL) {
        flags |= kDx12ResFlagDepthStencil;
    }
    entry.state_flags = flags;

    ID3D12Resource* replaced_native = nullptr;
    uint64_t replaced_vram = 0;
    std::shared_ptr<UmaSyncState> retired_uma;
    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(entry.base_va);
        if (it != by_va_.end()) {
            unindex_pages_locked(it->second.base_va, it->second.size_bytes);
            retired_uma = detach_uma_sync_state_locked(it->second);
            if (it->second.native_res) {
                replaced_native = it->second.native_res;
                replaced_vram = it->second.native_vram_bytes;
                it->second.native_res = nullptr;
            }
            it->second = entry;
            sync_dirty_sets_locked(entry.base_va, it->second);
        } else {
            by_va_.emplace(entry.base_va, entry);
        }
        index_pages_locked(entry.base_va, entry.size_bytes);
    }
    retire_uma_sync_state(std::move(retired_uma));

    if (replaced_native) {
        dx12_slot70_on_resource_evicted(entry.base_va, replaced_native);
        promoted_native_count_.fetch_sub(1, std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(replaced_vram, std::memory_order_relaxed);
        enqueue_deferred_native_release(replaced_native, latest_frame_.load(std::memory_order_relaxed), replaced_vram);
    }
    registered_total_.fetch_add(1, std::memory_order_relaxed);
}

bool Dx12ResourceTracker::register_untracked_texture(uint64_t base_va,
                                                     const D3D12_RESOURCE_DESC& desc,
                                                     uint64_t size_bytes,
                                                     bool allow_replace) {
    if (base_va == 0 || size_bytes == 0 || !initialized_.load(std::memory_order_acquire)) return false;
    if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) return false;

    TrackedEntry entry{};
    entry.base_va = base_va;
    entry.size_bytes = size_bytes;
    entry.guest_res = nullptr;
    entry.desc = desc;
    entry.heap_type = D3D12_HEAP_TYPE_DEFAULT;
    entry.current_state = D3D12_RESOURCE_STATE_COMMON;
    entry.last_used_frame = latest_frame_.load(std::memory_order_relaxed);

    uint32_t flags = kDx12ResFlagDirtyCpuWrite;
    if (is_scarlett_tiled_layout(desc.Layout)) {
        flags |= kDx12ResFlagTiledSw4kbS;
    }
    entry.state_flags = flags;

    struct RetiredNative {
        uint64_t        base_va = 0;
        ID3D12Resource* res = nullptr;
        uint64_t        vram_bytes = 0;
    };
    std::vector<RetiredNative> retired_natives;
    {
        std::unique_lock lk(map_mtx_);
        const uint64_t end_va = base_va + size_bytes;
        std::vector<uint64_t> overlap_keys;
        auto it = by_va_.upper_bound(base_va);
        if (it != by_va_.begin()) {
            --it;
            if (it->second.base_va + it->second.size_bytes <= base_va) {
                ++it;
            }
        }
        while (it != by_va_.end() && it->second.base_va < end_va) {
            if (ranges_overlap(it->second.base_va, it->second.base_va + it->second.size_bytes, base_va, end_va)) {
                if (!allow_replace) {
                    // Packed 4 KiB-aligned textures (e.g. RAGE UI BC3 sprites) can have a conservative
                    // Scarlett layout size (mip tail / 64 KiB padding) that extends into the next adjacent
                    // texture. Trim the tail instead of dropping registration completely.
                    if (it->second.base_va > base_va && (it->second.base_va - base_va) >= 4096ULL) {
                        entry.size_bytes = it->second.base_va - base_va;
                        break;
                    }
                    return false;
                }
                if ((it->second.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil | kDx12ResFlagBuffer)) != 0u) {
                    return false;
                }
                overlap_keys.push_back(it->first);
            }
            ++it;
        }
        std::vector<std::shared_ptr<UmaSyncState>> retired_uma;
        for (uint64_t key : overlap_keys) {
            auto oit = by_va_.find(key);
            if (oit == by_va_.end()) continue;
            unindex_pages_locked(oit->second.base_va, oit->second.size_bytes);
            erase_from_dirty_sets_locked(oit->second.base_va);
            if (auto st = detach_uma_sync_state_locked(oit->second)) {
                retired_uma.push_back(std::move(st));
            }
            if (oit->second.native_res) {
                retired_natives.push_back({oit->second.base_va, oit->second.native_res, oit->second.native_vram_bytes});
                oit->second.native_res = nullptr;
            }
            by_va_.erase(oit);
        }
        auto [ins_it, inserted] = by_va_.emplace(entry.base_va, entry);
        if (inserted) {
            sync_dirty_sets_locked(entry.base_va, ins_it->second);
        }
        index_pages_locked(entry.base_va, entry.size_bytes);
        if (overlap_keys.empty()) {
            registered_total_.fetch_add(1, std::memory_order_relaxed);
        }
        lk.unlock();
        for (auto& st : retired_uma) {
            retire_uma_sync_state(std::move(st));
        }
    }

    const uint64_t retire_frame = latest_frame_.load(std::memory_order_relaxed);
    for (const auto& rn : retired_natives) {
        dx12_slot70_on_resource_evicted(rn.base_va, rn.res);
        promoted_native_count_.fetch_sub(1, std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(rn.vram_bytes, std::memory_order_relaxed);
        enqueue_deferred_native_release(rn.res, retire_frame, rn.vram_bytes);
    }
    return true;
}

void Dx12ResourceTracker::unregister_resource(MendozaResourceX* res) {
    if (!res || res->gpu_va == 0) return;

    ID3D12Resource* to_retire = nullptr;
    uint64_t retired_vram = 0;
    uint64_t retired_va = 0;
    std::shared_ptr<UmaSyncState> retired_uma;
    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(res->gpu_va);
        if (it != by_va_.end() && it->second.guest_res == res) {
            unindex_pages_locked(it->second.base_va, it->second.size_bytes);
            retired_va = it->second.base_va;
            to_retire = it->second.native_res;
            retired_vram = it->second.native_vram_bytes;
            erase_from_dirty_sets_locked(it->second.base_va);
            retired_uma = detach_uma_sync_state_locked(it->second);
            by_va_.erase(it);
        }
    }
    retire_uma_sync_state(std::move(retired_uma));

    if (to_retire) {
        dx12_slot70_on_resource_evicted(retired_va, to_retire);
        promoted_native_count_.fetch_sub(1, std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(retired_vram, std::memory_order_relaxed);
        enqueue_deferred_native_release(to_retire, latest_frame_.load(std::memory_order_relaxed), retired_vram);
    }
}

bool Dx12ResourceTracker::resolve_va(uint64_t gpu_va, Dx12ResolvedResource& out) {
    out = {};
    if (gpu_va == 0 || !initialized_.load(std::memory_order_acquire)) return false;

    va_lookups_.fetch_add(1, std::memory_order_relaxed);

    std::shared_lock lk(map_mtx_);
    const uint64_t page = gpu_va >> kPageShift;
    const auto& shard = shards_[shard_for_page(page)];
    if (auto pit = shard.page_to_base_va.find(page); pit != shard.page_to_base_va.end()) {
        if (auto it = by_va_.find(pit->second); it != by_va_.end()) {
            const auto& e = it->second;
            if (gpu_va >= e.base_va && gpu_va < e.base_va + e.size_bytes) {
                va_shard_hits_.fetch_add(1, std::memory_order_relaxed);
                out.guest_res = e.guest_res;
                out.native_res = e.native_res;
                out.base_va = e.base_va;
                out.offset = gpu_va - e.base_va;
                out.size_bytes = e.size_bytes;
                out.state_flags = e.state_flags;
                out.last_cpu_row_pitch = e.last_cpu_row_pitch;
                out.current_state = e.current_state;
                out.desc = e.desc;
                return true;
            }
        }
    }

    // Fallback: ordered interval map lookup
    auto it = by_va_.upper_bound(gpu_va);
    if (it == by_va_.begin()) return false;
    --it;
    const auto& e = it->second;
    if (gpu_va >= e.base_va && gpu_va < e.base_va + e.size_bytes) {
        va_map_hits_.fetch_add(1, std::memory_order_relaxed);
        out.guest_res = e.guest_res;
        out.native_res = e.native_res;
        out.base_va = e.base_va;
        out.offset = gpu_va - e.base_va;
        out.size_bytes = e.size_bytes;
        out.state_flags = e.state_flags;
        out.last_cpu_row_pitch = e.last_cpu_row_pitch;
        out.current_state = e.current_state;
        out.desc = e.desc;
        return true;
    }
    return false;
}

ID3D12Resource* Dx12ResourceTracker::acquire_native_resource(uint64_t base_va,
                                                             D3D12_RESOURCE_STATES initial_state,
                                                             bool allow_promote) {
    if (base_va == 0 || !initialized_.load(std::memory_order_acquire)) return nullptr;

    D3D12_RESOURCE_DESC desc_copy{};
    uint64_t res_size = 0;
    const uint64_t cur_frame = latest_frame_.load(std::memory_order_relaxed);

    ID3D12Resource* hit_res = nullptr;
    bool need_touch_lru = false;
    {
        std::shared_lock lk(map_mtx_);
        auto it = by_va_.find(base_va);
        if (it == by_va_.end()) return nullptr;
        if (it->second.native_res) {
            hit_res = it->second.native_res;
            hit_res->AddRef();
            need_touch_lru = (it->second.last_used_frame < cur_frame);
        } else {
            if (!allow_promote) return nullptr;
            desc_copy = it->second.desc;
            res_size = it->second.size_bytes;
        }
    }
    if (hit_res) {
        if (need_touch_lru) {
            std::unique_lock lk(map_mtx_);
            if (auto it = by_va_.find(base_va);
                it != by_va_.end() && it->second.last_used_frame < cur_frame) {
                it->second.last_used_frame = cur_frame;
            }
        }
        return hit_res;
    }

    // Refuse promotion while an active host unmap covers this VA range
    {
        std::lock_guard ulk(unmap_mtx_);
        if (overlaps_active_unmap_locked(base_va, base_va + res_size)) {
            return nullptr;
        }
    }

    // Match native buffer size to tracker allocation size (Scarlett Width=0/small -> 64 KiB backing)
    if (desc_copy.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && desc_copy.Width < res_size) {
        desc_copy.Width = res_size;
    }

    uint64_t alloc_bytes = 0;
    ID3D12Resource* created = Dx12MemoryManager::instance().create_default_resource(
        desc_copy, initial_state, &alloc_bytes);
    if (!created) return nullptr;

    ID3D12Resource* result = nullptr;
    bool discard_created = false;
    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(base_va);
        if (it == by_va_.end()) {
            discard_created = true;
        } else if (it->second.native_res) {
            result = it->second.native_res;
            result->AddRef();
            discard_created = true;
        } else {
            it->second.native_res = created;
            it->second.native_vram_bytes = alloc_bytes;
            it->second.current_state = initial_state;
            it->second.state_flags |= kDx12ResFlagPromotedDefault;
            it->second.state_flags &= ~kDx12ResFlagEvicted;
            if ((it->second.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil)) == 0 &&
                ((it->second.guest_res && it->second.guest_res->cpu_ptr) ||
                 (!it->second.guest_res && it->second.desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER))) {
                it->second.state_flags |= kDx12ResFlagDirtyCpuWrite;
            }
            it->second.last_used_frame = cur_frame;
            sync_dirty_sets_locked(base_va, it->second);
            promoted_native_count_.fetch_add(1, std::memory_order_relaxed);
            promoted_vram_bytes_.fetch_add(alloc_bytes, std::memory_order_relaxed);
            result = created;
            result->AddRef(); // caller's ref; tracker holds the owning ref
        }
    }

    if (discard_created) {
        created->Release();
    }
    return result;
}

void Dx12ResourceTracker::touch_va_lru(uint64_t gpu_va) {
    if (gpu_va == 0 || !initialized_.load(std::memory_order_acquire)) return;
    const uint64_t cur_frame = latest_frame_.load(std::memory_order_relaxed);
    uint64_t base_va = 0;
    {
        std::shared_lock lk(map_mtx_);
        auto it = by_va_.find(gpu_va);
        if (it == by_va_.end()) {
            const uint64_t page = gpu_va >> kPageShift;
            const auto& shard = shards_[shard_for_page(page)];
            auto pit = shard.page_to_base_va.find(page);
            if (pit == shard.page_to_base_va.end()) return;
            it = by_va_.find(pit->second);
            if (it == by_va_.end() || gpu_va < it->second.base_va ||
                gpu_va >= it->second.base_va + it->second.size_bytes) {
                return;
            }
        }
        if (!it->second.native_res || it->second.last_used_frame >= cur_frame) return;
        base_va = it->second.base_va;
    }
    if (base_va != 0) {
        std::unique_lock lk(map_mtx_);
        if (auto it = by_va_.find(base_va);
            it != by_va_.end() && it->second.native_res && it->second.last_used_frame < cur_frame) {
            it->second.last_used_frame = cur_frame;
        }
    }
}

void Dx12ResourceTracker::set_resource_state(uint64_t base_va, D3D12_RESOURCE_STATES new_state) {
    if (base_va == 0) return;
    std::unique_lock lk(map_mtx_);
    if (auto it = by_va_.find(base_va); it != by_va_.end()) {
        it->second.current_state = new_state;
        it->second.last_used_frame = latest_frame_.load(std::memory_order_relaxed);
    }
}

D3D12_RESOURCE_STATES Dx12ResourceTracker::get_resource_state(uint64_t base_va) const {
    if (base_va == 0) return D3D12_RESOURCE_STATE_COMMON;
    std::shared_lock lk(map_mtx_);
    if (auto it = by_va_.find(base_va); it != by_va_.end()) {
        return it->second.current_state;
    }
    return D3D12_RESOURCE_STATE_COMMON;
}

void Dx12ResourceTracker::clear_dirty_flag(uint64_t base_va) {
    if (base_va == 0) return;
    std::unique_lock lk(map_mtx_);
    if (auto it = by_va_.find(base_va); it != by_va_.end()) {
        it->second.state_flags &= ~(kDx12ResFlagDirtyCpuWrite | kDx12ResFlagDirtyCpuSubRanges);
        it->second.dirty_cpu_ranges.clear();
        it->second.dirty_subranges_overflow = false;
        it->second.last_used_frame = latest_frame_.load(std::memory_order_relaxed);
        sync_dirty_sets_locked(base_va, it->second);
    }
}

void Dx12ResourceTracker::mark_gpu_written(uint64_t base_va) {
    if (base_va == 0) return;
    std::unique_lock lk(map_mtx_);
    if (auto it = by_va_.find(base_va); it != by_va_.end()) {
        it->second.state_flags |= kDx12ResFlagGpuWritten;
        if (it->second.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
            (it->second.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0) {
            it->second.state_flags &= ~kDx12ResFlagDirtyCpuWrite;
        }
        it->second.last_used_frame = latest_frame_.load(std::memory_order_relaxed);
        sync_dirty_sets_locked(base_va, it->second);
    }
}

size_t Dx12ResourceTracker::collect_dirty_tiled_vas(std::vector<uint64_t>& out_vas, size_t max_count) {
    out_vas.clear();
    if (max_count == 0 || !initialized_.load(std::memory_order_acquire)) return 0;
    if (dirty_tiled_count_.load(std::memory_order_acquire) == 0u) return 0;

    std::shared_lock lk(map_mtx_);
    for (uint64_t va : dirty_tiled_vas_) {
        auto it = by_va_.find(va);
        if (it == by_va_.end()) continue;
        const auto& entry = it->second;
        if ((entry.state_flags & (kDx12ResFlagTiledSw4kbS | kDx12ResFlagDirtyCpuWrite)) ==
            (kDx12ResFlagTiledSw4kbS | kDx12ResFlagDirtyCpuWrite)) {
            out_vas.push_back(va);
            if (out_vas.size() >= max_count) break;
        }
    }
    return out_vas.size();
}

size_t Dx12ResourceTracker::collect_dirty_promoted_vas(std::vector<uint64_t>& out_vas,
                                                       bool want_buffers,
                                                       size_t max_count) {
    out_vas.clear();
    if (max_count == 0 || !initialized_.load(std::memory_order_acquire)) return 0;
    if (dirty_promoted_count_.load(std::memory_order_acquire) == 0u) return 0;

    std::shared_lock lk(map_mtx_);
    for (uint64_t va : dirty_promoted_vas_) {
        auto it = by_va_.find(va);
        if (it == by_va_.end()) continue;
        const auto& entry = it->second;
        if (!entry.native_res) continue;
        const bool has_full_dirty = (entry.state_flags & kDx12ResFlagDirtyCpuWrite) != 0;
        const bool has_sub_dirty  = (entry.state_flags & kDx12ResFlagDirtyCpuSubRanges) != 0 &&
                                    !entry.dirty_cpu_ranges.empty();
        if (!has_full_dirty && !has_sub_dirty) continue;
        if ((entry.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil)) != 0) continue;
        const bool is_buf = (entry.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER);
        if (is_buf != want_buffers) continue;
        if (is_buf && want_buffers && entry.guest_res && entry.guest_res->cpu_ptr &&
            (entry.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0) {
            // CPU-backed UAVs use the incremental 4 KiB/64 B UMA synchronizer.
            continue;
        }
        if (is_buf &&
            (entry.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0 &&
            (entry.state_flags & kDx12ResFlagGpuWritten) != 0 &&
            !has_sub_dirty) {
            continue;
        }
        out_vas.push_back(va);
        if (out_vas.size() >= max_count) break;
    }
    return out_vas.size();
}

namespace {
constexpr uint64_t kDirtySubRangeMergeGap = 0ULL;
constexpr size_t   kMaxDirtySubRanges     = 64u;

bool add_coalesced_dirty_range(std::vector<Dx12DirtyByteRange>& ranges, uint64_t off, uint64_t sz) {
    if (sz == 0ULL) return false;
    const uint64_t start = off;
    const uint64_t end   = (UINT64_MAX - off < sz) ? UINT64_MAX : (off + sz);

    size_t i = 0;
    while (i < ranges.size() &&
           (ranges[i].offset + ranges[i].size + kDirtySubRangeMergeGap) < start) {
        ++i;
    }
    uint64_t merged_start = start;
    uint64_t merged_end   = end;
    size_t j = i;
    while (j < ranges.size() &&
           ranges[j].offset <= ((UINT64_MAX - kDirtySubRangeMergeGap < merged_end) ? UINT64_MAX : (merged_end + kDirtySubRangeMergeGap))) {
        const uint64_t r_start = ranges[j].offset;
        const uint64_t r_end   = (UINT64_MAX - r_start < ranges[j].size) ? UINT64_MAX : (r_start + ranges[j].size);
        if (r_start < merged_start) merged_start = r_start;
        if (r_end > merged_end) merged_end = r_end;
        ++j;
    }
    const Dx12DirtyByteRange merged{merged_start, merged_end - merged_start};
    if (i == j) {
        ranges.insert(ranges.begin() + static_cast<ptrdiff_t>(i), merged);
    } else {
        ranges[i] = merged;
        if (j > i + 1u) {
            ranges.erase(ranges.begin() + static_cast<ptrdiff_t>(i + 1u),
                         ranges.begin() + static_cast<ptrdiff_t>(j));
        }
    }
    bool overflowed = false;
    while (ranges.size() > kMaxDirtySubRanges) {
        overflowed = true;
        // Merge the two ranges with the smallest gap to keep memory bounded without dropping CPU writes.
        size_t best_idx = 0;
        uint64_t best_gap = UINT64_MAX;
        for (size_t k = 0; k + 1u < ranges.size(); ++k) {
            const uint64_t a_end = ranges[k].offset + ranges[k].size;
            const uint64_t b_st  = ranges[k + 1u].offset;
            const uint64_t gap   = (b_st > a_end) ? (b_st - a_end) : 0ULL;
            if (gap < best_gap) {
                best_gap = gap;
                best_idx = k;
            }
        }
        const uint64_t a_st  = ranges[best_idx].offset;
        const uint64_t b_end = ranges[best_idx + 1u].offset + ranges[best_idx + 1u].size;
        const uint64_t a_end = a_st + ranges[best_idx].size;
        const uint64_t new_end = (b_end > a_end) ? b_end : a_end;
        ranges[best_idx].size = new_end - a_st;
        ranges.erase(ranges.begin() + static_cast<ptrdiff_t>(best_idx + 1u));
    }
    return overflowed;
}
} // namespace

size_t Dx12ResourceTracker::take_dirty_cpu_ranges(uint64_t base_va,
                                                  std::vector<Dx12DirtyByteRange>& out_ranges) {
    out_ranges.clear();
    if (base_va == 0) return 0;
    std::unique_lock lk(map_mtx_);
    if (auto it = by_va_.find(base_va); it != by_va_.end()) {
        if (!it->second.dirty_cpu_ranges.empty()) {
            out_ranges.swap(it->second.dirty_cpu_ranges);
        }
        it->second.state_flags &= ~kDx12ResFlagDirtyCpuSubRanges;
        it->second.last_used_frame = latest_frame_.load(std::memory_order_relaxed);
        sync_dirty_sets_locked(base_va, it->second);
    }
    return out_ranges.size();
}

void Dx12ResourceTracker::restore_dirty_cpu_ranges(uint64_t base_va,
                                                   const std::vector<Dx12DirtyByteRange>& ranges) {
    if (base_va == 0 || ranges.empty()) return;
    std::unique_lock lk(map_mtx_);
    if (auto it = by_va_.find(base_va); it != by_va_.end() && it->second.native_res) {
        for (const auto& r : ranges) {
            if (r.offset < it->second.size_bytes && r.size > 0ULL) {
                const uint64_t clamped_sz = (std::min<uint64_t>)(r.size, it->second.size_bytes - r.offset);
                if (add_coalesced_dirty_range(it->second.dirty_cpu_ranges, r.offset, clamped_sz)) {
                    it->second.dirty_subranges_overflow = true;
                }
            }
        }
        if (!it->second.dirty_cpu_ranges.empty()) {
            it->second.state_flags |= kDx12ResFlagDirtyCpuSubRanges;
            ++it->second.dirty_subranges_gen;
            sync_dirty_sets_locked(base_va, it->second);
        }
    }
}

size_t Dx12ResourceTracker::collect_uma_sync_vas(std::vector<uint64_t>& out_vas,
                                                 size_t max_count) {
    out_vas.clear();
    if (max_count == 0u || !initialized_.load(std::memory_order_acquire)) return 0u;

    struct Candidate {
        uint64_t base_va = 0;
        uint64_t size_bytes = 0;
        uint64_t last_used = 0;
    };
    std::vector<Candidate> candidates;
    {
        std::shared_lock lk(map_mtx_);
        for (const auto& [base_va, entry] : by_va_) {
            if (!entry.native_res || !entry.guest_res || !entry.guest_res->cpu_ptr) continue;
            if (entry.desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) continue;
            if ((entry.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) == 0u) continue;
            candidates.push_back({base_va, entry.size_bytes, entry.last_used_frame});
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.size_bytes != b.size_bytes) return a.size_bytes > b.size_bytes;
        if (a.last_used != b.last_used) return a.last_used > b.last_used;
        return a.base_va < b.base_va;
    });
    const size_t count = (std::min)(max_count, candidates.size());
    out_vas.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        out_vas.push_back(candidates[i].base_va);
    }
    return out_vas.size();
}

bool Dx12ResourceTracker::prepare_uma_sync_plan(uint64_t base_va,
                                                 ID3D12Resource* expected_native,
                                                 uint64_t current_frame,
                                                 uint64_t max_copy_bytes,
                                                 size_t max_ranges,
                                                 Dx12UmaSyncPlan& out_plan) {
    out_plan = {};
    if (base_va == 0 || !expected_native || max_copy_bytes == 0ULL || max_ranges == 0u ||
        !initialized_.load(std::memory_order_acquire)) {
        return false;
    }

    // Phase 1: O(1) snapshot under map_mtx_ only; release map_mtx_ immediately.
    std::shared_ptr<UmaSyncState> state;
    std::shared_ptr<UmaSyncState> retired_old;
    const void* cpu_ptr = nullptr;
    uint64_t size_bytes = 0ULL;
    bool has_full_dirty = false;
    bool has_sub_dirty = false;
    bool sub_overflow_snap = false;
    uint64_t sub_gen_snap = 0ULL;
    std::vector<Dx12DirtyByteRange> dirty_ranges_snap;
    bool snapshot_ok = false;
    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(base_va);
        if (it != by_va_.end() && it->second.native_res == expected_native &&
            it->second.guest_res && it->second.guest_res->cpu_ptr &&
            it->second.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER &&
            (it->second.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0u) {
            state = ensure_uma_sync_state_locked(it->second, expected_native, retired_old);
            if (state) {
                cpu_ptr = it->second.guest_res->cpu_ptr;
                size_bytes = it->second.size_bytes;
                has_full_dirty = (it->second.state_flags & kDx12ResFlagDirtyCpuWrite) != 0u;
                has_sub_dirty  = (it->second.state_flags & kDx12ResFlagDirtyCpuSubRanges) != 0u;
                sub_overflow_snap = it->second.dirty_subranges_overflow;
                sub_gen_snap   = it->second.dirty_subranges_gen;
                if (!has_full_dirty && has_sub_dirty && !sub_overflow_snap && !it->second.dirty_cpu_ranges.empty()) {
                    const size_t n = (std::min<size_t>)(it->second.dirty_cpu_ranges.size(), kMaxDirtySubRanges);
                    dirty_ranges_snap.assign(it->second.dirty_cpu_ranges.begin(),
                                             it->second.dirty_cpu_ranges.begin() + n);
                }
                snapshot_ok = true;
            }
        }
    }
    // Always refund retired_old OUTSIDE map_mtx_ (state_mtx is never held under map_mtx_), even when
    // ensure_uma_sync_state_locked() failed with METADATA_CAP_HIT: zero uma_sync_metadata_bytes_ leaks.
    retire_uma_sync_state(std::move(retired_old));
    if (!snapshot_ok) return false;

    const uintptr_t cpu_base = reinterpret_cast<uintptr_t>(cpu_ptr);
    if (cpu_base == 0u || cpu_base > UINTPTR_MAX - size_bytes) return false;

    const auto scan_t0 = std::chrono::steady_clock::now();
    auto finish_time = [&]() {
        const auto scan_t1 = std::chrono::steady_clock::now();
        out_plan.scan_us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(scan_t1 - scan_t0).count());
        if (!out_plan.skipped_dedup) {
            uma_scans_.fetch_add(1u, std::memory_order_relaxed);
            uma_scan_us_.fetch_add(out_plan.scan_us, std::memory_order_relaxed);
        }
    };

    // Phase 2: per-resource lock ONLY (never blocks DStorage in notify_range_cpu_write()).
    std::lock_guard slk(state->state_mtx);
    if (state->retired || state->expected_native != expected_native) return false;

    const size_t page_count = state->page_hashes.size();
    if (page_count == 0u) return false;

    // Deduplication: <= 1 full sweep per frame per resource unless explicitly dirtied.
    if (!has_full_dirty && !has_sub_dirty &&
        state->last_synced_frame == current_frame &&
        state->next_scan_page == 0u) {
        out_plan.state = state;
        out_plan.base_va = base_va;
        out_plan.cpu_ptr = cpu_ptr;
        out_plan.native_res = expected_native;
        out_plan.size_bytes = size_bytes;
        out_plan.current_frame = current_frame;
        out_plan.start_page = 0u;
        out_plan.stop_page = 0u;
        out_plan.scan_complete = true;
        out_plan.reached_end = true;
        out_plan.skipped_dedup = true;
        finish_time();
        return true;
    }

    const bool use_targeted_scan =
        (!has_full_dirty && has_sub_dirty && !sub_overflow_snap &&
         state->last_synced_frame == current_frame &&
         state->next_scan_page == 0u &&
         !dirty_ranges_snap.empty());

    size_t page_index = static_cast<size_t>(state->next_scan_page);
    if (page_index >= page_count) page_index = 0u;

    out_plan.state = state;
    out_plan.base_va = base_va;
    out_plan.cpu_ptr = cpu_ptr;
    out_plan.native_res = expected_native;
    out_plan.size_bytes = size_bytes;
    out_plan.current_frame = current_frame;
    out_plan.start_page = use_targeted_scan ? 0u : static_cast<uint32_t>(page_index);
    out_plan.stop_page = out_plan.start_page;
    out_plan.is_targeted = use_targeted_scan;
    out_plan.dirty_subranges_gen = sub_gen_snap;

    const uint64_t capped_copy_bytes = (std::min<uint64_t>)(max_copy_bytes, kMaxUmaPlanCopyBytes);
    const size_t capped_ranges = (std::min<size_t>)(max_ranges, kMaxUmaRangesPerPlan);
    uint64_t remaining_budget = capped_copy_bytes;
    uint64_t remaining_packed = (kMaxUmaPlanCopyBytes > 256ULL) ? (kMaxUmaPlanCopyBytes - 256ULL) : 0ULL;
    size_t range_count = 0u;              // ops after multi-page coalescing (1 op per contiguous span)
    uint64_t last_range_end = UINT64_MAX; // end offset of the last accumulated range across pages

    const uintptr_t buf_end = cpu_base + static_cast<uintptr_t>(size_bytes);
    alignas(16) std::array<uint8_t, static_cast<size_t>(kUmaPageBytes)> scratch{};

    auto eval_page = [&](size_t p_idx,
                         uint64_t page_off,
                         uint64_t valid_bytes,
                         uint64_t new_hash,
                         uint64_t curr_nz_mask,
                         uint64_t readable_lines_mask) -> bool {
        ++out_plan.pages_scanned;
        const uint64_t old_hash = state->page_hashes[p_idx];
        if (new_hash == old_hash) {
            return true; // O(1) unchanged page skip
        }

        const uint64_t old_bits = state->nonzero_bits64[p_idx];
        uint64_t next_bits = old_bits;
        uint64_t copy_mask = 0ULL;
        uint64_t eval_mask = readable_lines_mask;
        while (eval_mask != 0ULL) {
            const uint64_t bit = eval_mask & (~eval_mask + 1ULL);
            eval_mask ^= bit;
            const bool curr_nz = (curr_nz_mask & bit) != 0ULL;
            const bool prev_nz = (old_bits & bit) != 0ULL;
            if (curr_nz) {
                copy_mask |= bit;
                next_bits |= bit;
            } else {
                next_bits &= ~bit;
                if (prev_nz) {
                    copy_mask |= bit; // non-zero -> zero sync
                }
            }
        }

        if (copy_mask == 0ULL) {
            // Never copy curr_nonzero==0 && prev_nonzero==0 (preserves GPU-only 0x15FFD60).
            out_plan.hash_only_pages.push_back({static_cast<uint32_t>(p_idx), new_hash, next_bits});
            return true;
        }

        uint64_t page_copy_bytes = 0ULL;
        uint64_t page_packed_bytes = 0ULL;
        size_t page_ranges = 0u;
        uint64_t first_range_off = 0ULL;
        uint64_t last_range_off = 0ULL;
        uint64_t last_range_size = 0ULL;
        for (size_t line = 0; line < 64u;) {
            if ((copy_mask & (1ULL << line)) == 0ULL) {
                ++line;
                continue;
            }
            const size_t first = line;
            while (line < 64u && (copy_mask & (1ULL << line)) != 0ULL) ++line;
            const uint64_t range_off = static_cast<uint64_t>(first) * kUmaLineBytes;
            const uint64_t rsz = (std::min<uint64_t>)(
                static_cast<uint64_t>(line - first) * kUmaLineBytes,
                valid_bytes - range_off);
            page_copy_bytes += rsz;
            page_packed_bytes += (rsz + 63ULL) & ~63ULL;
            if (page_ranges == 0u) first_range_off = range_off;
            last_range_off = range_off;
            last_range_size = rsz;
            ++page_ranges;
        }

        // Multi-page coalescing (strict gap == 0): the first range of this page merges into the previous
        // contiguous op ONLY when it starts exactly where the previous page's last range ended (exact 4 KiB
        // border, no intermediate curr_nz==0 && prev_nz==0 line). Skipped (hash-equal) and hash-only pages
        // never update last_range_end, so GPU-only lines are never bridged.
        const bool coalesce_first = (last_range_end == (page_off + first_range_off));
        const size_t added_ops = coalesce_first ? (page_ranges - 1u) : page_ranges;

        if (page_copy_bytes > remaining_budget ||
            page_packed_bytes > remaining_packed ||
            range_count + added_ops > capped_ranges) {
            out_plan.stop_page = static_cast<uint32_t>(p_idx);
            out_plan.reached_end = false;
            out_plan.scan_complete = false;
            return false;
        }

        ++out_plan.pages_dirty;
        Dx12UmaSyncPagePlan page_plan{};
        page_plan.page_index = static_cast<uint32_t>(p_idx);
        page_plan.new_hash = new_hash;
        page_plan.new_nonzero_bits = next_bits;
        page_plan.ranges.reserve(page_ranges);
        for (size_t line = 0; line < 64u;) {
            if ((copy_mask & (1ULL << line)) == 0ULL) {
                ++line;
                continue;
            }
            const size_t first = line;
            while (line < 64u && (copy_mask & (1ULL << line)) != 0ULL) ++line;
            const uint64_t range_off = static_cast<uint64_t>(first) * kUmaLineBytes;
            const uint64_t rsz = (std::min<uint64_t>)(
                static_cast<uint64_t>(line - first) * kUmaLineBytes,
                valid_bytes - range_off);
            page_plan.ranges.push_back({page_off + range_off, rsz});
            for (size_t sel = first; sel < line; ++sel) {
                ++out_plan.lines_copied;
                const uint64_t b = (1ULL << sel);
                if ((old_bits & b) != 0ULL && (next_bits & b) == 0ULL) {
                    ++out_plan.lines_zeroed;
                    ++page_plan.lines_zeroed;
                }
            }
        }
        remaining_budget -= page_copy_bytes;
        remaining_packed -= page_packed_bytes;
        out_plan.bytes_copied += page_copy_bytes;
        out_plan.packed_bytes += page_packed_bytes;
        range_count += added_ops;
        last_range_end = page_off + last_range_off + last_range_size;
        out_plan.pages.push_back(std::move(page_plan));
        return true;
    };

    auto scan_border_page = [&](size_t p_idx, bool& out_seh_fail) -> bool {
        out_seh_fail = false;
        const uint64_t page_off = static_cast<uint64_t>(p_idx) * kUmaPageBytes;
        const uint64_t valid_bytes = (std::min<uint64_t>)(kUmaPageBytes, size_bytes - page_off);
        const uintptr_t p_start = cpu_base + static_cast<uintptr_t>(page_off);
        const uintptr_t p_end = p_start + static_cast<uintptr_t>(valid_bytes);
        scratch.fill(0);
        std::array<uint8_t, 64> cov{};

        uintptr_t pcur = p_start;
        while (pcur < p_end) {
            uintptr_t re_raw = 0;
            bool readable = false;
            bool from_cache = false;
            if (!com_query_mem_region_cached(pcur, re_raw, readable, &from_cache)) {
                out_seh_fail = true;
                return false;
            }
            const uintptr_t re = (re_raw > pcur && re_raw <= UINTPTR_MAX) ? re_raw : p_end;
            uintptr_t pnext = (std::min<uintptr_t>)(p_end, re);
            if (pnext <= pcur) {
                out_seh_fail = true;
                return false;
            }
            if (readable) {
                const size_t rel = static_cast<size_t>(pcur - p_start);
                size_t csz = static_cast<size_t>(pnext - pcur);
                bool copied = seh_copy_uma_region(scratch.data() + rel,
                                                  reinterpret_cast<const void*>(pcur), csz);
                if (!copied && from_cache) {
                    com_invalidate_mem_probe_addr(pcur);
                    MEMORY_BASIC_INFORMATION pmbi{};
                    if (VirtualQuery(reinterpret_cast<const void*>(pcur), &pmbi, sizeof(pmbi)) == 0u) {
                        out_seh_fail = true;
                        return false;
                    }
                    const uintptr_t fresh_rb = reinterpret_cast<uintptr_t>(pmbi.BaseAddress);
                    const uintptr_t fresh_re_raw = fresh_rb + pmbi.RegionSize;
                    const uintptr_t fresh_re = (fresh_re_raw > fresh_rb && fresh_re_raw <= UINTPTR_MAX) ? fresh_re_raw : p_end;
                    pnext = (std::min<uintptr_t>)(p_end, fresh_re);
                    if (pnext <= pcur) {
                        out_seh_fail = true;
                        return false;
                    }
                    if (pmbi.State != MEM_COMMIT || !uma_protection_readable(pmbi.Protect)) {
                        pcur = pnext;
                        continue;
                    }
                    csz = static_cast<size_t>(pnext - pcur);
                    copied = seh_copy_uma_region(scratch.data() + rel,
                                                 reinterpret_cast<const void*>(pcur), csz);
                }
                if (!copied) {
                    out_seh_fail = true;
                    return false;
                }
                // Update per-line coverage in O(lines), never byte-by-byte.
                const size_t first_line = rel >> 6u;
                const size_t last_line = (rel + csz - 1u) >> 6u;
                for (size_t ln = first_line; ln <= last_line && ln < 64u; ++ln) {
                    const size_t ls = ln << 6u;
                    const size_t le = (std::min<size_t>)(ls + 64u, static_cast<size_t>(valid_bytes));
                    const size_t ov_s = (std::max<size_t>)(rel, ls);
                    const size_t ov_e = (std::min<size_t>)(rel + csz, le);
                    if (ov_e > ov_s) {
                        cov[ln] = static_cast<uint8_t>((std::min<size_t>)(64u, cov[ln] + (ov_e - ov_s)));
                    }
                }
            }
            pcur = pnext;
        }

        uint64_t readable_mask = 0ULL;
        for (size_t ln = 0; ln < 64u; ++ln) {
            const size_t ls = ln << 6u;
            if (ls >= valid_bytes) break;
            const size_t need = static_cast<size_t>((std::min<uint64_t>)(kUmaLineBytes, valid_bytes - ls));
            if (cov[ln] >= need) readable_mask |= (1ULL << ln);
        }
        uint64_t new_hash = 0ULL;
        uint64_t curr_nz_mask = 0ULL;
        hash_uma_buffer_u64(scratch.data(), static_cast<size_t>(valid_bytes), new_hash, curr_nz_mask);
        return eval_page(p_idx, page_off, valid_bytes, new_hash, curr_nz_mask, readable_mask);
    };

    auto hash_page_with_retry = [&](uintptr_t p_start, bool from_cache,
                                    uint64_t& out_hash, uint64_t& out_nz_mask,
                                    bool& out_still_readable) -> bool {
        out_still_readable = true;
        if (seh_hash_uma_page_u64(reinterpret_cast<const void*>(p_start), out_hash, out_nz_mask)) {
            return true;
        }
        if (!from_cache) return false;
        com_invalidate_mem_probe_addr(p_start);
        MEMORY_BASIC_INFORMATION fmbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(p_start), &fmbi, sizeof(fmbi)) == 0u) {
            return false;
        }
        const uintptr_t frb = reinterpret_cast<uintptr_t>(fmbi.BaseAddress);
        const uintptr_t fre = frb + fmbi.RegionSize;
        if (fmbi.State != MEM_COMMIT || !uma_protection_readable(fmbi.Protect) ||
            fre < (p_start + static_cast<uintptr_t>(kUmaPageBytes))) {
            out_still_readable = false;
            return false;
        }
        return seh_hash_uma_page_u64(reinterpret_cast<const void*>(p_start), out_hash, out_nz_mask);
    };

    if (use_targeted_scan) {
        std::vector<uint32_t> target_pages;
        target_pages.reserve(64u);
        bool target_overflow = false;
        for (const auto& r : dirty_ranges_snap) {
            if (r.size == 0ULL || r.offset >= size_bytes) continue;
            const uint64_t clamped_end = (std::min<uint64_t>)(
                size_bytes,
                (UINT64_MAX - r.offset < r.size) ? UINT64_MAX : (r.offset + r.size));
            if (clamped_end <= r.offset) continue;
            const uint32_t p_first = static_cast<uint32_t>(r.offset / kUmaPageBytes);
            const uint32_t p_last  = static_cast<uint32_t>((clamped_end - 1ULL) / kUmaPageBytes);
            const uint32_t p_cap   = static_cast<uint32_t>(page_count - 1u);
            const uint32_t hi = (std::min<uint32_t>)(p_last, p_cap);
            for (uint32_t p = p_first; p <= hi; ++p) {
                if (target_pages.size() >= 4096u) {
                    target_overflow = true;
                    break;
                }
                target_pages.push_back(p);
            }
            if (target_overflow) break;
        }
        if (target_overflow) {
            out_plan.is_targeted = false;
            out_plan.start_page = static_cast<uint32_t>(page_index);
            out_plan.stop_page = out_plan.start_page;
        } else {
            std::sort(target_pages.begin(), target_pages.end());
            target_pages.erase(std::unique(target_pages.begin(), target_pages.end()), target_pages.end());

            uintptr_t cached_seg_end = 0;
            bool cached_readable = false;
            bool cached_from_tls = false;
            for (uint32_t p_u32 : target_pages) {
                const size_t p_idx = static_cast<size_t>(p_u32);
                const uint64_t p_off = static_cast<uint64_t>(p_idx) * kUmaPageBytes;
                const uint64_t valid_bytes = (std::min<uint64_t>)(kUmaPageBytes, size_bytes - p_off);
                const uintptr_t p_start = cpu_base + static_cast<uintptr_t>(p_off);
                const uintptr_t p_end = p_start + static_cast<uintptr_t>(valid_bytes);
                if (p_start >= cached_seg_end) {
                    uintptr_t raw_end = 0;
                    if (!com_query_mem_region_cached(p_start, raw_end, cached_readable, &cached_from_tls)) {
                        out_plan.stop_page = p_u32;
                        out_plan.reached_end = false;
                        out_plan.scan_complete = false;
                        finish_time();
                        return true;
                    }
                    const uintptr_t region_end = (raw_end > p_start && raw_end <= UINTPTR_MAX) ? raw_end : buf_end;
                    cached_seg_end = (std::min<uintptr_t>)(buf_end, region_end);
                    if (cached_seg_end <= p_start) {
                        out_plan.stop_page = p_u32;
                        out_plan.reached_end = false;
                        out_plan.scan_complete = false;
                        finish_time();
                        return true;
                    }
                }
                if (!cached_readable) {
                    if (cached_seg_end >= p_end) continue;
                    bool seh_fail = false;
                    if (!scan_border_page(p_idx, seh_fail)) {
                        if (seh_fail) {
                            out_plan.stop_page = p_u32;
                            out_plan.reached_end = false;
                            out_plan.scan_complete = false;
                        }
                        finish_time();
                        return true;
                    }
                    continue;
                }
                if (p_end <= cached_seg_end && valid_bytes == kUmaPageBytes) {
                    uint64_t new_hash = 0ULL;
                    uint64_t curr_nz_mask = 0ULL;
                    bool still_readable = true;
                    if (!hash_page_with_retry(p_start, cached_from_tls, new_hash, curr_nz_mask, still_readable)) {
                        cached_seg_end = 0;
                        if (!still_readable) {
                            bool seh_fail = false;
                            if (!scan_border_page(p_idx, seh_fail)) {
                                if (seh_fail) {
                                    out_plan.stop_page = p_u32;
                                    out_plan.reached_end = false;
                                    out_plan.scan_complete = false;
                                }
                                finish_time();
                                return true;
                            }
                            continue;
                        }
                        out_plan.stop_page = p_u32;
                        out_plan.reached_end = false;
                        out_plan.scan_complete = false;
                        finish_time();
                        return true;
                    }
                    if (!eval_page(p_idx, p_off, kUmaPageBytes, new_hash, curr_nz_mask, ~0ULL)) {
                        finish_time();
                        return true;
                    }
                } else {
                    bool seh_fail = false;
                    if (!scan_border_page(p_idx, seh_fail)) {
                        if (seh_fail) {
                            out_plan.stop_page = p_u32;
                            out_plan.reached_end = false;
                            out_plan.scan_complete = false;
                        }
                        finish_time();
                        return true;
                    }
                }
            }
            out_plan.stop_page = static_cast<uint32_t>(page_count);
            out_plan.reached_end = true;
            out_plan.scan_complete = true;
            finish_time();
            return true;
        }
    }

    // Outer loop: cached region lookup per MEMORY_BASIC_INFORMATION region.
    while (page_index < page_count) {
        const uint64_t page_off = static_cast<uint64_t>(page_index) * kUmaPageBytes;
        const uintptr_t cur = cpu_base + static_cast<uintptr_t>(page_off);
        uintptr_t raw_end = 0;
        bool region_readable = false;
        bool region_from_cache = false;
        if (!com_query_mem_region_cached(cur, raw_end, region_readable, &region_from_cache)) {
            out_plan.stop_page = static_cast<uint32_t>(page_index);
            out_plan.reached_end = false;
            out_plan.scan_complete = false;
            finish_time();
            return true;
        }
        const uintptr_t region_end = (raw_end > cur && raw_end <= UINTPTR_MAX) ? raw_end : buf_end;
        const uintptr_t seg_end = (std::min<uintptr_t>)(buf_end, region_end);
        if (seg_end <= cur) {
            out_plan.stop_page = static_cast<uint32_t>(page_index);
            out_plan.reached_end = false;
            out_plan.scan_complete = false;
            finish_time();
            return true;
        }

        if (!region_readable) {
            const uint64_t end_off = static_cast<uint64_t>(seg_end - cpu_base);
            const size_t full_skip_end = (end_off >= size_bytes)
                ? page_count
                : static_cast<size_t>(end_off / kUmaPageBytes);
            if (full_skip_end > page_index) {
                page_index = full_skip_end;
                continue;
            }
            // Region ends mid-page: process that single boundary page so readable tail isn't skipped.
            bool seh_fail = false;
            if (!scan_border_page(page_index, seh_fail)) {
                if (seh_fail) {
                    out_plan.stop_page = static_cast<uint32_t>(page_index);
                    out_plan.reached_end = false;
                    out_plan.scan_complete = false;
                }
                finish_time();
                return true;
            }
            ++page_index;
            continue;
        }

        // Fast path: iterate all pages within this committed readable region with zero extra VirtualQuery.
        while (page_index < page_count) {
            const uint64_t p_off = static_cast<uint64_t>(page_index) * kUmaPageBytes;
            const uint64_t valid_bytes = (std::min<uint64_t>)(kUmaPageBytes, size_bytes - p_off);
            const uintptr_t p_start = cpu_base + static_cast<uintptr_t>(p_off);
            const uintptr_t p_end = p_start + static_cast<uintptr_t>(valid_bytes);
            if (p_start >= seg_end) break;

            if (p_end <= seg_end && valid_bytes == kUmaPageBytes) {
                uint64_t new_hash = 0ULL;
                uint64_t curr_nz_mask = 0ULL;
                bool still_readable = true;
                if (!hash_page_with_retry(p_start, region_from_cache, new_hash, curr_nz_mask, still_readable)) {
                    if (!still_readable) {
                        bool seh_fail = false;
                        if (!scan_border_page(page_index, seh_fail)) {
                            if (seh_fail) {
                                out_plan.stop_page = static_cast<uint32_t>(page_index);
                                out_plan.reached_end = false;
                                out_plan.scan_complete = false;
                            }
                            finish_time();
                            return true;
                        }
                        ++page_index;
                        break;
                    }
                    out_plan.stop_page = static_cast<uint32_t>(page_index);
                    out_plan.reached_end = false;
                    out_plan.scan_complete = false;
                    finish_time();
                    return true;
                }
                if (!eval_page(page_index, p_off, kUmaPageBytes, new_hash, curr_nz_mask, ~0ULL)) {
                    finish_time();
                    return true;
                }
                ++page_index;
            } else {
                // Boundary or final tail page (< 4096 B).
                bool seh_fail = false;
                if (!scan_border_page(page_index, seh_fail)) {
                    if (seh_fail) {
                        out_plan.stop_page = static_cast<uint32_t>(page_index);
                        out_plan.reached_end = false;
                        out_plan.scan_complete = false;
                    }
                    finish_time();
                    return true;
                }
                ++page_index;
            }
        }
    }

    out_plan.stop_page = static_cast<uint32_t>(page_count);
    out_plan.reached_end = true;
    out_plan.scan_complete = true;
    finish_time();
    return true;
}

uint32_t Dx12ResourceTracker::commit_uma_sync_plan(const Dx12UmaSyncPlan& plan,
                                                   uint32_t completed_prefix_count,
                                                   bool stopped_early,
                                                   uint32_t first_unemitted_page) {
    if (!plan.state || plan.skipped_dedup) return 0u;

    const uint32_t safe_prefix = (std::min<uint32_t>)(
        completed_prefix_count, static_cast<uint32_t>(plan.pages.size()));
    const bool all_emitted = (!stopped_early && safe_prefix == plan.pages.size());

    bool should_clear_dirty_flags = false;
    uint32_t resulting_next_page = 0u;
    {
        // Lock order invariant: NEVER acquire map_mtx_ while holding state->state_mtx.
        std::lock_guard slk(plan.state->state_mtx);
        if (plan.state->retired) return 0u;

        const size_t page_count = plan.state->page_hashes.size();
        for (const auto& hz : plan.hash_only_pages) {
            if (!all_emitted && hz.page_index >= first_unemitted_page) continue;
            if (hz.page_index < page_count) {
                plan.state->page_hashes[hz.page_index] = hz.new_hash;
                plan.state->nonzero_bits64[hz.page_index] = hz.new_nonzero_bits;
            }
        }
        for (uint32_t i = 0u; i < safe_prefix; ++i) {
            const auto& page = plan.pages[i];
            if (page.page_index < page_count) {
                plan.state->page_hashes[page.page_index] = page.new_hash;
                plan.state->nonzero_bits64[page.page_index] = page.new_nonzero_bits;
            }
        }

        if (plan.is_targeted) {
            if (all_emitted && plan.reached_end) {
                should_clear_dirty_flags = true;
            }
            // Keep next_scan_page untouched (0) for targeted scans.
        } else if (all_emitted) {
            if (plan.reached_end) {
                plan.state->next_scan_page = 0u;
                plan.state->last_synced_frame = plan.current_frame;
                should_clear_dirty_flags = true;
            } else {
                plan.state->next_scan_page = plan.stop_page;
            }
        } else {
            plan.state->next_scan_page = first_unemitted_page;
        }
        resulting_next_page = plan.state->next_scan_page;
    }

    if (should_clear_dirty_flags && plan.base_va != 0u && plan.native_res != nullptr) {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(plan.base_va);
        if (it != by_va_.end() &&
            it->second.native_res == plan.native_res &&
            it->second.uma_state == plan.state) {
            if (!plan.is_targeted) {
                it->second.state_flags &= ~kDx12ResFlagDirtyCpuWrite;
            }
            if (it->second.dirty_subranges_gen == plan.dirty_subranges_gen) {
                it->second.state_flags &= ~kDx12ResFlagDirtyCpuSubRanges;
                it->second.dirty_cpu_ranges.clear();
                if (!plan.is_targeted && all_emitted && plan.reached_end) {
                    it->second.dirty_subranges_overflow = false;
                }
            }
            sync_dirty_sets_locked(plan.base_va, it->second);
        }
    }
    return resulting_next_page;
}

Dx12UmaTelemetry Dx12ResourceTracker::get_uma_telemetry() const {
    Dx12UmaTelemetry t{};
    t.scans    = uma_scans_.load(std::memory_order_relaxed);
    t.scan_us  = uma_scan_us_.load(std::memory_order_relaxed);
    t.exec_us  = uma_exec_us_.load(std::memory_order_relaxed);
    t.bytes    = uma_bytes_.load(std::memory_order_relaxed);
    t.ops      = uma_ops_.load(std::memory_order_relaxed);
    t.zeroed   = uma_zeroed_.load(std::memory_order_relaxed);
    t.no_slice = uma_no_slice_.load(std::memory_order_relaxed);
    t.meta_cap = uma_meta_cap_.load(std::memory_order_relaxed);
    return t;
}

void Dx12ResourceTracker::note_uma_exec(uint64_t exec_us, uint64_t bytes,
                                        uint64_t ops, uint64_t lines_zeroed) {
    uma_exec_us_.fetch_add(exec_us, std::memory_order_relaxed);
    uma_bytes_.fetch_add(bytes, std::memory_order_relaxed);
    uma_ops_.fetch_add(ops, std::memory_order_relaxed);
    uma_zeroed_.fetch_add(lines_zeroed, std::memory_order_relaxed);
}

void Dx12ResourceTracker::note_uma_no_slice() {
    uma_no_slice_.fetch_add(1u, std::memory_order_relaxed);
}

std::string Dx12ResourceTracker::format_uma_telemetry(const Dx12UmaTelemetry& t) {
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "uma(sc=%llu ms=%.1f mb=%.1f ops=%llu z=%llu nosl=%llu mcap=%llu)",
                  static_cast<unsigned long long>(t.scans),
                  static_cast<double>(t.scan_us + t.exec_us) / 1000.0,
                  static_cast<double>(t.bytes) / (1024.0 * 1024.0),
                  static_cast<unsigned long long>(t.ops),
                  static_cast<unsigned long long>(t.zeroed),
                  static_cast<unsigned long long>(t.no_slice),
                  static_cast<unsigned long long>(t.meta_cap));
    return std::string(buf);
}

std::string Dx12ResourceTracker::format_uma_telemetry_since(Dx12UmaTelemetry& io_prev) const {
    const Dx12UmaTelemetry cur = get_uma_telemetry();
    const auto sat_sub = [](uint64_t a, uint64_t b) { return a - (std::min<uint64_t>)(a, b); };
    Dx12UmaTelemetry delta{};
    delta.scans    = sat_sub(cur.scans, io_prev.scans);
    delta.scan_us  = sat_sub(cur.scan_us, io_prev.scan_us);
    delta.exec_us  = sat_sub(cur.exec_us, io_prev.exec_us);
    delta.bytes    = sat_sub(cur.bytes, io_prev.bytes);
    delta.ops      = sat_sub(cur.ops, io_prev.ops);
    delta.zeroed   = sat_sub(cur.zeroed, io_prev.zeroed);
    delta.no_slice = sat_sub(cur.no_slice, io_prev.no_slice);
    delta.meta_cap = sat_sub(cur.meta_cap, io_prev.meta_cap);
    io_prev = cur;
    return format_uma_telemetry(delta);
}

void Dx12ResourceTracker::begin_host_unmap(uint64_t va, uint64_t size_bytes) {
    if (va == 0 || size_bytes == 0) return;
    unmap_barriers_.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard lk(unmap_mtx_);
        active_unmaps_.push_back({va, va + size_bytes});
    }
    evict_host_imported_buffers_sync(va, size_bytes);
}

void Dx12ResourceTracker::end_host_unmap(uint64_t va, uint64_t size_bytes) {
    if (va == 0 || size_bytes == 0) return;
    const uint64_t end = va + size_bytes;
    std::lock_guard lk(unmap_mtx_);
    for (auto it = active_unmaps_.begin(); it != active_unmaps_.end(); ++it) {
        if (it->start == va && it->end == end) {
            active_unmaps_.erase(it);
            break;
        }
    }
}

void Dx12ResourceTracker::evict_host_imported_buffers_sync(uint64_t va, uint64_t size_bytes) {
    if (va == 0 || size_bytes == 0 || !initialized_.load(std::memory_order_acquire)) return;

    const uint64_t end = va + size_bytes;
    std::vector<std::pair<uint64_t, ID3D12Resource*>> evicted;
    std::vector<std::shared_ptr<UmaSyncState>> retired_uma;
    uint64_t evicted_vram = 0;

    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.lower_bound(va);
        if (it != by_va_.begin()) --it;
        while (it != by_va_.end() && it->first < end) {
            auto& e = it->second;
            if (ranges_overlap(e.base_va, e.base_va + e.size_bytes, va, end)) {
                if (e.native_res) {
                    evicted.emplace_back(e.base_va, e.native_res);
                    evicted_vram += e.native_vram_bytes;
                    if (auto st = detach_uma_sync_state_locked(e)) {
                        retired_uma.push_back(std::move(st));
                    }
                    e.native_res = nullptr;
                    e.native_vram_bytes = 0;
                    e.state_flags &= ~(kDx12ResFlagPromotedDefault | kDx12ResFlagGpuWritten | kDx12ResFlagDirtyCpuSubRanges);
                    e.state_flags |= kDx12ResFlagEvicted;
                    e.dirty_cpu_ranges.clear();
                    e.dirty_subranges_overflow = false;
                    sync_dirty_sets_locked(e.base_va, e);
                }
            }
            ++it;
        }
    }
    for (auto& st : retired_uma) {
        retire_uma_sync_state(std::move(st));
    }

    if (!evicted.empty()) {
        for (const auto& [bva, r] : evicted) {
            dx12_slot70_on_resource_evicted(bva, r);
        }
        if (Dx12MemoryManager::instance().zero_copy_section_enabled()) {
            // Drain GPU before releasing native copies covering unmapped host memory
            Dx12MemoryManager::instance().flush_uploads_sync();
            Dx12ContextManager::instance().wait_for_gpu_idle();
            for (const auto& [bva, r] : evicted) {
                (void)bva;
                if (r) r->Release();
            }
        } else {
            // DEFAULT-heap copies do not alias host memory; retire them safely after in-flight frames
            // instead of stalling every streaming unmap on wait_for_gpu_idle().
            const uint64_t cur_frame = latest_frame_.load(std::memory_order_relaxed);
            for (const auto& [bva, r] : evicted) {
                (void)bva;
                if (r) enqueue_deferred_native_release(r, cur_frame);
            }
        }
        promoted_native_count_.fetch_sub(evicted.size(), std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(evicted_vram, std::memory_order_relaxed);
        sync_evictions_.fetch_add(evicted.size(), std::memory_order_relaxed);
    }
}

bool Dx12ResourceTracker::defer_host_virtual_free(void* ptr, size_t size_bytes, uint64_t current_frame) {
    if (!ptr || !initialized_.load(std::memory_order_acquire)) return false;

    const uint64_t va = reinterpret_cast<uint64_t>(ptr);
    const uint64_t end = va + static_cast<uint64_t>(size_bytes > 0 ? size_bytes : 4096u);

    // Only defer if a tracked GPU resource still references this range
    bool tracked_overlap = false;
    {
        std::shared_lock lk(map_mtx_);
        auto it = by_va_.lower_bound(va);
        if (it != by_va_.begin()) --it;
        while (it != by_va_.end() && it->first < end) {
            if (ranges_overlap(it->second.base_va, it->second.base_va + it->second.size_bytes, va, end)) {
                tracked_overlap = true;
                break;
            }
            ++it;
        }
    }
    if (!tracked_overlap) return false;

    evict_host_imported_buffers_sync(va, end - va);

    std::vector<void*> emergency_reclaim;
    const uint64_t sub_fence = Dx12CommandExecutor::instance().pending_or_next_gpu_fence();
    const uint64_t retire_frame = (sub_fence > 0ULL) ? (current_frame + 1ULL) : (current_frame + kDeferredRetireLatencyFrames);
    {
        std::lock_guard lk(defer_mtx_);
        if (deferred_free_bytes_ + size_bytes > kMaxDeferredHostFreeBytes) {
            while (!deferred_frees_.empty()) {
                emergency_reclaim.push_back(deferred_frees_.front().ptr);
                deferred_frees_.pop_front();
            }
            deferred_free_bytes_ = 0;
        }
        deferred_frees_.push_back({ptr, size_bytes, retire_frame, sub_fence});
        deferred_free_bytes_ += size_bytes;
        deferred_free_count_atomic_.store(deferred_frees_.size(), std::memory_order_relaxed);
        deferred_free_bytes_atomic_.store(deferred_free_bytes_, std::memory_order_relaxed);
        deferred_frees_queued_.fetch_add(1, std::memory_order_relaxed);
    }

    if (!emergency_reclaim.empty()) {
        Dx12ContextManager::instance().wait_for_gpu_idle();
        for (void* p : emergency_reclaim) {
            if (p) {
                VirtualFree(p, 0, MEM_RELEASE);
                deferred_frees_reclaimed_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        com_invalidate_mem_probe_cache();
    }
    return true;
}

void Dx12ResourceTracker::notify_subresource_cpu_write(uint64_t base_va, uint32_t row_pitch_bytes) {
    if (base_va == 0 || !initialized_.load(std::memory_order_acquire)) return;
    dirty_cpu_writes_.fetch_add(1, std::memory_order_relaxed);

    std::unique_lock lk(map_mtx_);
    auto it = by_va_.upper_bound(base_va);
    if (it == by_va_.begin()) return;
    --it;
    auto& e = it->second;
    if (base_va >= e.base_va && base_va < e.base_va + e.size_bytes) {
        e.state_flags |= kDx12ResFlagDirtyCpuWrite;
        e.last_cpu_row_pitch = row_pitch_bytes;
        e.last_used_frame = latest_frame_.load(std::memory_order_relaxed);
        sync_dirty_sets_locked(e.base_va, e);
        if (e.state_flags & kDx12ResFlagTiledSw4kbS) {
            dirty_tiled_sw4kbs_.fetch_add(1, std::memory_order_relaxed);
        }
    }
}

void Dx12ResourceTracker::notify_range_cpu_write(uint64_t va, uint64_t size_bytes, bool hint_sw4kbs,
                                                 bool clear_sw4kbs, uint32_t row_pitch_bytes) {
    if (va == 0 || size_bytes == 0 || !initialized_.load(std::memory_order_acquire)) return;

    const uint64_t cur_frame = latest_frame_.load(std::memory_order_relaxed);
    bool touched = false;

    auto mark_range_locked = [&](uint64_t r_va, uint64_t r_size) {
        const uint64_t end = r_va + r_size;
        auto it = by_va_.lower_bound(r_va);
        if (it != by_va_.begin()) --it;
        while (it != by_va_.end() && it->first < end) {
            auto& e = it->second;
            if (ranges_overlap(e.base_va, e.base_va + e.size_bytes, r_va, end)) {
                const bool is_gpu_written_uav_buf =
                    (e.desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) &&
                    ((e.desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS) != 0) &&
                    ((e.state_flags & kDx12ResFlagGpuWritten) != 0);
                if (is_gpu_written_uav_buf) {
                    const uint64_t e_end = e.base_va + e.size_bytes;
                    const uint64_t ov_start = (r_va > e.base_va) ? r_va : e.base_va;
                    const uint64_t ov_end = (end < e_end) ? end : e_end;
                    if (ov_end > ov_start) {
                        if (add_coalesced_dirty_range(e.dirty_cpu_ranges, ov_start - e.base_va, ov_end - ov_start)) {
                            e.dirty_subranges_overflow = true;
                        }
                        e.state_flags |= kDx12ResFlagDirtyCpuSubRanges;
                        ++e.dirty_subranges_gen;
                        e.last_used_frame = cur_frame;
                        sync_dirty_sets_locked(e.base_va, e);
                        touched = true;
                    }
                    ++it;
                    continue;
                }
                e.state_flags |= kDx12ResFlagDirtyCpuWrite;
                if (clear_sw4kbs) {
                    e.state_flags &= ~kDx12ResFlagTiledSw4kbS;
                    e.last_cpu_row_pitch = row_pitch_bytes;
                } else {
                    if (row_pitch_bytes > 0u) {
                        e.last_cpu_row_pitch = row_pitch_bytes;
                    }
                    if (hint_sw4kbs && e.desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
                        e.state_flags |= kDx12ResFlagTiledSw4kbS;
                    }
                }
                e.last_used_frame = cur_frame;
                sync_dirty_sets_locked(e.base_va, e);
                if (e.state_flags & kDx12ResFlagTiledSw4kbS) {
                    dirty_tiled_sw4kbs_.fetch_add(1, std::memory_order_relaxed);
                }
                touched = true;
            }
            ++it;
        }
    };

    uint64_t alias_va_alt = 0;
    {
        std::unique_lock lk(map_mtx_);
        mark_range_locked(va, size_bytes);
        uintptr_t alias_gpu = 0, alias_cpu = 0;
        size_t alias_sz = 0;
        mendoza::os::get_phys_alias_info(alias_gpu, alias_cpu, alias_sz);
        if (alias_gpu != 0 && alias_cpu != 0 && alias_sz != 0) {
            if (va >= alias_cpu && (va - alias_cpu) < alias_sz) {
                alias_va_alt = alias_gpu + (va - alias_cpu);
                mark_range_locked(alias_va_alt, size_bytes);
            } else if (va >= alias_gpu && (va - alias_gpu) < alias_sz) {
                alias_va_alt = alias_cpu + (va - alias_gpu);
                mark_range_locked(alias_va_alt, size_bytes);
            }
        }
    }
    dx12_alias_buf_mark_dirty_range(va, size_bytes);
    if (alias_va_alt != 0ULL) {
        dx12_alias_buf_mark_dirty_range(alias_va_alt, size_bytes);
    }

    if (touched) {
        dirty_cpu_writes_.fetch_add(1, std::memory_order_relaxed);
    }
}

uint64_t Dx12ResourceTracker::evict_cold_resources_lru(uint64_t current_frame,
                                                       uint64_t min_age_frames,
                                                       uint64_t target_reclaim_bytes,
                                                       uint64_t* out_evicted_count) {
    if (out_evicted_count) *out_evicted_count = 0;
    if (!initialized_.load(std::memory_order_acquire)) return 0;

    struct Candidate {
        uint64_t base_va;
        uint64_t last_frame;
        uint64_t vram_bytes;
    };
    std::vector<Candidate> candidates;

    {
        std::shared_lock lk(map_mtx_);
        for (const auto& [va, e] : by_va_) {
            if (!e.native_res) continue;
            if (e.state_flags & (kDx12ResFlagRenderTarget | kDx12ResFlagDepthStencil)) continue;
            if (current_frame > e.last_used_frame &&
                (current_frame - e.last_used_frame) > min_age_frames) {
                candidates.push_back({va, e.last_used_frame, e.native_vram_bytes});
            }
        }
    }

    if (candidates.empty()) return 0;

    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.last_frame < b.last_frame; });

    std::vector<std::pair<uint64_t, ID3D12Resource*>> to_release;
    std::vector<std::shared_ptr<UmaSyncState>> retired_uma;
    uint64_t reclaimed = 0;

    {
        std::unique_lock lk(map_mtx_);
        for (const auto& c : candidates) {
            if (reclaimed >= target_reclaim_bytes) break;
            auto it = by_va_.find(c.base_va);
            if (it == by_va_.end() || !it->second.native_res) continue;
            to_release.emplace_back(it->second.base_va, it->second.native_res);
            reclaimed += it->second.native_vram_bytes;
            if (auto st = detach_uma_sync_state_locked(it->second)) {
                retired_uma.push_back(std::move(st));
            }
            it->second.native_res = nullptr;
            it->second.native_vram_bytes = 0;
            it->second.state_flags &= ~(kDx12ResFlagPromotedDefault | kDx12ResFlagGpuWritten | kDx12ResFlagDirtyCpuSubRanges);
            it->second.state_flags |= kDx12ResFlagEvicted;
            it->second.dirty_cpu_ranges.clear();
            it->second.dirty_subranges_overflow = false;
            sync_dirty_sets_locked(it->second.base_va, it->second);
        }
    }
    for (auto& st : retired_uma) {
        retire_uma_sync_state(std::move(st));
    }

    if (!to_release.empty()) {
        // Invalidate persistent & frame descriptor caches BEFORE retiring evicted resources (prevents LRU UAF).
        for (const auto& [bva, r] : to_release) {
            dx12_slot70_on_resource_evicted(bva, r);
        }
        // Retire evicted DEFAULT-heap resources cleanly after in-flight frames instead of
        // calling synchronous wait_for_gpu_idle() inside streaming loops (avoids stalls & 0x887A0005).
        const uint64_t cur_frame = latest_frame_.load(std::memory_order_relaxed);
        for (const auto& [bva, r] : to_release) {
            (void)bva;
            if (r) enqueue_deferred_native_release(r, cur_frame);
        }
        promoted_native_count_.fetch_sub(to_release.size(), std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(reclaimed, std::memory_order_relaxed);
        lru_evictions_.fetch_add(to_release.size(), std::memory_order_relaxed);
        if (out_evicted_count) *out_evicted_count = to_release.size();
    }
    return reclaimed;
}

Dx12ResourceTrackerStats Dx12ResourceTracker::get_stats() const {
    Dx12ResourceTrackerStats st{};
    {
        std::shared_lock lk(map_mtx_);
        st.active_resources = by_va_.size();
    }
    st.registered_resources = registered_total_.load(std::memory_order_relaxed);
    st.promoted_native_count = promoted_native_count_.load(std::memory_order_relaxed);
    st.promoted_vram_bytes = promoted_vram_bytes_.load(std::memory_order_relaxed);
    st.va_lookups = va_lookups_.load(std::memory_order_relaxed);
    st.va_shard_hits = va_shard_hits_.load(std::memory_order_relaxed);
    st.va_map_hits = va_map_hits_.load(std::memory_order_relaxed);
    st.dirty_cpu_writes = dirty_cpu_writes_.load(std::memory_order_relaxed);
    st.dirty_tiled_sw4kbs_count = dirty_tiled_sw4kbs_.load(std::memory_order_relaxed);
    st.unmap_barriers = unmap_barriers_.load(std::memory_order_relaxed);
    st.sync_evictions = sync_evictions_.load(std::memory_order_relaxed);
    st.deferred_frees_queued = deferred_frees_queued_.load(std::memory_order_relaxed);
    st.deferred_frees_reclaimed = deferred_frees_reclaimed_.load(std::memory_order_relaxed);
    st.lru_evictions = lru_evictions_.load(std::memory_order_relaxed);
    return st;
}

} // namespace mendoza::gpu

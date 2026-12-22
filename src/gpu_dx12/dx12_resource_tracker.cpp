// ============================================================================
//  Mendoza | GTA VI — DirectX 12 Resource & VA Aliasing Tracker (Fase M2)
// ============================================================================

#include "dx12_resource_tracker.h"

#include "dx12_com_wrappers.h"
#include "../os_vfs/memory_emulation.h"
#include "dx12_context.h"
#include "dx12_memory.h"
#include "dx12_slot70.h"

#include <spdlog/spdlog.h>

#include <algorithm>
#include <atomic>

namespace mendoza::gpu {

namespace {

constexpr uint64_t kDeferredRetireLatencyFrames = 6ULL;
constexpr size_t   kMaxDeferredHostFreeBytes    = 128ULL * 1024ULL * 1024ULL; // protect 24 GB host RAM

bool is_scarlett_tiled_layout(D3D12_TEXTURE_LAYOUT layout) {
    const uint32_t raw = static_cast<uint32_t>(layout);
    // In Scarlett D3D12.X, Layout == 0x100u is LINEAR (256B-aligned row pitch), not tiled.
    return raw > 0x100u || layout == D3D12_TEXTURE_LAYOUT_64KB_STANDARD_SWIZZLE;
}

bool ranges_overlap(uint64_t a_start, uint64_t a_end, uint64_t b_start, uint64_t b_end) {
    return a_start < b_end && b_start < a_end;
}

} // namespace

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
    {
        std::unique_lock lk(map_mtx_);
        for (auto& [va, entry] : by_va_) {
            (void)va;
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

    for (ID3D12Resource* r : to_release) {
        if (r) r->Release();
    }

    {
        std::lock_guard lk(defer_mtx_);
        for (auto& item : deferred_native_releases_) {
            if (item.resource) item.resource->Release();
        }
        deferred_native_releases_.clear();

        for (auto& df : deferred_frees_) {
            if (df.ptr) {
                VirtualFree(df.ptr, 0, MEM_RELEASE);
                deferred_frees_reclaimed_.fetch_add(1, std::memory_order_relaxed);
            }
        }
        deferred_frees_.clear();
        deferred_free_bytes_ = 0;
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

    std::vector<ID3D12Resource*> release_now;
    std::vector<void*> free_now;
    {
        std::lock_guard lk(defer_mtx_);
        while (!deferred_native_releases_.empty() &&
               deferred_native_releases_.front().retire_frame <= frame_id) {
            release_now.push_back(deferred_native_releases_.front().resource);
            deferred_native_releases_.pop_front();
        }
        while (!deferred_frees_.empty() &&
               deferred_frees_.front().retire_frame <= frame_id) {
            free_now.push_back(deferred_frees_.front().ptr);
            if (deferred_free_bytes_ >= deferred_frees_.front().size_bytes) {
                deferred_free_bytes_ -= deferred_frees_.front().size_bytes;
            } else {
                deferred_free_bytes_ = 0;
            }
            deferred_frees_.pop_front();
        }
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

void Dx12ResourceTracker::enqueue_deferred_native_release(ID3D12Resource* res, uint64_t frame) {
    if (!res) return;
    if (!initialized_.load(std::memory_order_acquire)) {
        res->Release();
        return;
    }
    std::lock_guard lk(defer_mtx_);
    deferred_native_releases_.push_back({res, frame + kDeferredRetireLatencyFrames});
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
    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(entry.base_va);
        if (it != by_va_.end()) {
            unindex_pages_locked(it->second.base_va, it->second.size_bytes);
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

    if (replaced_native) {
        dx12_slot70_on_resource_evicted(entry.base_va, replaced_native);
        promoted_native_count_.fetch_sub(1, std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(replaced_vram, std::memory_order_relaxed);
        enqueue_deferred_native_release(replaced_native, latest_frame_.load(std::memory_order_relaxed));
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
        for (uint64_t key : overlap_keys) {
            auto oit = by_va_.find(key);
            if (oit == by_va_.end()) continue;
            unindex_pages_locked(oit->second.base_va, oit->second.size_bytes);
            erase_from_dirty_sets_locked(oit->second.base_va);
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
    }

    const uint64_t retire_frame = latest_frame_.load(std::memory_order_relaxed);
    for (const auto& rn : retired_natives) {
        dx12_slot70_on_resource_evicted(rn.base_va, rn.res);
        promoted_native_count_.fetch_sub(1, std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(rn.vram_bytes, std::memory_order_relaxed);
        enqueue_deferred_native_release(rn.res, retire_frame);
    }
    return true;
}

void Dx12ResourceTracker::unregister_resource(MendozaResourceX* res) {
    if (!res || res->gpu_va == 0) return;

    ID3D12Resource* to_retire = nullptr;
    uint64_t retired_vram = 0;
    uint64_t retired_va = 0;
    {
        std::unique_lock lk(map_mtx_);
        auto it = by_va_.find(res->gpu_va);
        if (it != by_va_.end() && it->second.guest_res == res) {
            unindex_pages_locked(it->second.base_va, it->second.size_bytes);
            retired_va = it->second.base_va;
            to_retire = it->second.native_res;
            retired_vram = it->second.native_vram_bytes;
            erase_from_dirty_sets_locked(it->second.base_va);
            by_va_.erase(it);
        }
    }

    if (to_retire) {
        dx12_slot70_on_resource_evicted(retired_va, to_retire);
        promoted_native_count_.fetch_sub(1, std::memory_order_relaxed);
        promoted_vram_bytes_.fetch_sub(retired_vram, std::memory_order_relaxed);
        enqueue_deferred_native_release(to_retire, latest_frame_.load(std::memory_order_relaxed));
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
constexpr uint64_t kDirtySubRangeMergeGap = 4096ULL;
constexpr size_t   kMaxDirtySubRanges     = 64u;

void add_coalesced_dirty_range(std::vector<Dx12DirtyByteRange>& ranges, uint64_t off, uint64_t sz) {
    if (sz == 0ULL) return;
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
    while (ranges.size() > kMaxDirtySubRanges) {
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
                add_coalesced_dirty_range(it->second.dirty_cpu_ranges, r.offset, clamped_sz);
            }
        }
        if (!it->second.dirty_cpu_ranges.empty()) {
            it->second.state_flags |= kDx12ResFlagDirtyCpuSubRanges;
            sync_dirty_sets_locked(base_va, it->second);
        }
    }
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
                    e.native_res = nullptr;
                    e.native_vram_bytes = 0;
                    e.state_flags &= ~(kDx12ResFlagPromotedDefault | kDx12ResFlagGpuWritten | kDx12ResFlagDirtyCpuSubRanges);
                    e.state_flags |= kDx12ResFlagEvicted;
                    e.dirty_cpu_ranges.clear();
                    sync_dirty_sets_locked(e.base_va, e);
                }
            }
            ++it;
        }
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
    {
        std::lock_guard lk(defer_mtx_);
        if (deferred_free_bytes_ + size_bytes > kMaxDeferredHostFreeBytes) {
            while (!deferred_frees_.empty()) {
                emergency_reclaim.push_back(deferred_frees_.front().ptr);
                deferred_frees_.pop_front();
            }
            deferred_free_bytes_ = 0;
        }
        deferred_frees_.push_back({ptr, size_bytes, current_frame + kDeferredRetireLatencyFrames});
        deferred_free_bytes_ += size_bytes;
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
                        add_coalesced_dirty_range(e.dirty_cpu_ranges, ov_start - e.base_va, ov_end - ov_start);
                        e.state_flags |= kDx12ResFlagDirtyCpuSubRanges;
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

    std::unique_lock lk(map_mtx_);
    mark_range_locked(va, size_bytes);
    uintptr_t alias_gpu = 0, alias_cpu = 0;
    size_t alias_sz = 0;
    mendoza::os::get_phys_alias_info(alias_gpu, alias_cpu, alias_sz);
    if (alias_gpu != 0 && alias_cpu != 0 && alias_sz != 0) {
        if (va >= alias_cpu && (va - alias_cpu) < alias_sz) {
            mark_range_locked(alias_gpu + (va - alias_cpu), size_bytes);
        } else if (va >= alias_gpu && (va - alias_gpu) < alias_sz) {
            mark_range_locked(alias_cpu + (va - alias_gpu), size_bytes);
        }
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
    uint64_t reclaimed = 0;

    {
        std::unique_lock lk(map_mtx_);
        for (const auto& c : candidates) {
            if (reclaimed >= target_reclaim_bytes) break;
            auto it = by_va_.find(c.base_va);
            if (it == by_va_.end() || !it->second.native_res) continue;
            to_release.emplace_back(it->second.base_va, it->second.native_res);
            reclaimed += it->second.native_vram_bytes;
            it->second.native_res = nullptr;
            it->second.native_vram_bytes = 0;
            it->second.state_flags &= ~(kDx12ResFlagPromotedDefault | kDx12ResFlagGpuWritten | kDx12ResFlagDirtyCpuSubRanges);
            it->second.state_flags |= kDx12ResFlagEvicted;
            it->second.dirty_cpu_ranges.clear();
            sync_dirty_sets_locked(it->second.base_va, it->second);
        }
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
